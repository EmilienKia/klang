# Types

[← Index](../index.md)

K is a statically-typed language. Every expression has a type determined at compile time.

---

## Contents

1. [Primitive types](#1-primitive-types)
2. [Indirection types — overview](#2-indirection-types--overview)
3. [Reference (`&`)](#3-reference-)
4. [Link (`+`)](#4-link-)
5. [View (`?`)](#5-view-)
6. [Pointer (`*`)](#6-pointer-)
7. [Owner (`!`)](#7-owner-)
8. [Drain (`#`)](#8-drain-)
9. [Indirection operators](#9-indirection-operators)
10. [Array types](#10-array-types)
    - 10.1 [Internal representation](#101-internal-representation)
    - 10.2 [Sized array value — `T[N]`](#102-sized-array-value--tn)
    - 10.3 [Sized array reference — `T[N]&`](#103-sized-array-reference--tn)
    - 10.4 [Unsized array reference — `T[]`](#104-unsized-array-reference--t)
    - 10.5 [Array assignment](#105-array-assignment)
    - 10.6 [Subscript operator](#106-subscript-operator)
    - 10.7 [Arrays of indirection types](#107-arrays-of-indirection-types)
    - 10.8 [Virtual member `size`](#108-virtual-member-size)
11. [Struct types](#11-struct-types)
12. [Function reference types](#12-function-reference-types)
    - 12.1 [Free function reference types](#121-free-function-reference-types)
    - 12.2 [Member function reference types](#122-member-function-reference-types)
13. [Type specifiers — grammar](#13-type-specifiers--grammar)
14. [Implicit conversions](#14-implicit-conversions)
    - 14.1 [Widening conversions (primitives)](#141-widening-conversions-no-data-loss)
    - 14.2 [Narrowing conversions](#142-narrowing-conversions-possible-data-loss)
    - 14.3 [Static indirection upcast (aggregate types)](#143-static-indirection-upcast-aggregate-types)
    - 14.4 [Dynamic indirection downcast (class/interface)](#144-dynamic-indirection-downcast-classinterface)
    - 14.5 [Owner upcast and downcast](#145-owner-upcast-and-downcast)
    - 14.6 [Explicit cast](#146-explicit-cast)
    - 14.7 [Implicit indirection-to-bool conversion](#147-implicit-indirection-to-bool-conversion)
15. [Const-ness](#15-const-ness)
16. [Enumeration types](#16-enumeration-types)

---

## 1. Primitive types

Primitive types are built-in types that represent scalar values.

### Integer types

| Keyword           | Bits | Signed | Range |
|-------------------|------|--------|-------|
| `bool`            | 1    | —      | `false` / `true` |
| `byte`            | 8    | yes    | −128 … 127 |
| `unsigned byte`   | 8    | no     | 0 … 255 |
| `char`            | 32   | no     | 0 … 4 294 967 295 (Unicode code point) |
| `short`           | 16   | yes    | −32 768 … 32 767 |
| `unsigned short`  | 16   | no     | 0 … 65 535 |
| `int`             | 32   | yes    | −2 147 483 648 … 2 147 483 647 |
| `unsigned int`    | 32   | no     | 0 … 4 294 967 295 |
| `long`            | 64   | yes    | −2⁶³ … 2⁶³−1 |
| `unsigned long`   | 64   | no     | 0 … 2⁶⁴−1 |

`byte` is a signed 8-bit integer; `unsigned byte` is its unsigned counterpart.
`char` is a distinct 32-bit unsigned Unicode character type (UTF-32). It has
no signed or unsigned variant, and `unsigned char` is not a valid type.
`unsigned` is a modifier for `byte`, `short`, `int`, and `long`.

### Floating-point types

| Keyword  | Bits | Standard          |
|----------|------|-------------------|
| `float`  | 32   | IEEE 754 single   |
| `double` | 64   | IEEE 754 double   |

### Boolean type

`bool` represents a boolean value: `true` or `false`.
`bool` is a distinct type from integer types.

---

## 2. Indirection types — overview

K has six indirection types.  Four of them form a 2×2 matrix along two independent axes; the
fifth — the *owner* — has additional ownership semantics and is described separately; the
sixth — the *drain* — adds resource-transfer semantics.

### The four observer indirections

|              | **Non-null** (strong) | **Nullable** |
|--------------|-----------------------|--------------|
| **Immutable binding** | `T&` — reference      | `T?` — view |
| **Mutable binding**   | `T+` — link           | `T*` — pointer |

* **Binding mutability** — whether the indirection variable can be *rebound* after
  initialisation (i.e. made to point to a different object).
* **Nullability** — whether the indirection may hold a null address at runtime.

All four observer types carry the address of an object of type `T`. They differ only in the
above properties; their bit-width and calling convention are identical.  They are called
**observers** because they do not own the pointed-to object — they are never responsible for
deleting it.

### The drain (`T#`)

`T#` is an **immutable binding**, **non-null** indirection with **drain permission**.
It behaves like a reference (`T&`) in most respects but additionally grants the consumer
the permission to *steal* the internal resources of the referenced object — a concept
similar to C++ move semantics but with simpler rules.

| Property | `T&` (reference) | `T#` (drain) |
|---|---|---|
| Immutable binding | yes | yes |
| Non-null | yes | yes |
| Drain permission | no | **yes** |
| Implicit from reference | — | **no** (explicit `#` required) |
| Implicit to reference | — | **yes** |

After draining, the source object must remain in a valid, reusable state (typically
equivalent to default construction).  Draining is optional — the consumer may choose to
simply read through the drain like a reference.

A reference is **not** implicitly convertible to a drain; the `#` operator must be used
explicitly. A drain **is** implicitly convertible to a reference, link, view, or pointer.

**Grammar (observer types, including drain):**

```
TypeSuffix:
    '&'    -- reference (immutable binding, non-null)
    | '+'  -- link      (mutable binding,   non-null)
    | '?'  -- view    (immutable binding, nullable)
    | '*'  -- pointer   (mutable binding,   nullable)
    | '#'  -- drain     (immutable binding, non-null, drain permission)
```

**Assignment semantics summary:**

| Type | `x = val` (val is a value) | `x = &y` / `x = lnk` (val is an indirection) |
|------|------|------|
| `T&` | assigns `val` to the referenced object | compile-time error (rebind forbidden) |
| `T+` | assigns `val` to the linked object | **rebinds** `x` to point to `y` |
| `T?` | compile-time error (rebind forbidden) | compile-time error (rebind forbidden) |
| `T*` | compile-time error (must use `*x = val`) | **rebinds** `x` to point to `y` |

**Null safety:**

Assigning or initialising a `T+` (link) from a nullable source (`T?` or `T*`) emits a
**compile-time warning** and inserts a **runtime null-check**; if the source is null at
runtime, a `NullAssignationError` (a `FatalError`) is thrown.

Dereferencing (`*x` or `x->m`) a `T?` or `T*` value likewise inserts a runtime null-check;
if null, a `NullDereferenceError` (a `FatalError`) is thrown.

**Static upcast (aggregate types):**

When `Derived` inherits from `Base`, an indirection of type `T<Derived>` can be implicitly
assigned to an indirection of type `T<Base>`.  
The pointer is adjusted at compile time via a GEP to address the `Base` sub-object.  
See [§14.3 — Static indirection upcast](#143-static-indirection-upcast-aggregate-types) for full details.

**Dynamic downcast (class/interface types):**

When a `Base` indirection may point to a `Derived` object at runtime (and both are `class` or
`interface` types), it can be assigned to a `Derived` indirection.  
A runtime RTTI check is emitted; on mismatch, null is assigned (and fatal for non-null
targets).  
See [§14.4 — Dynamic indirection downcast](#144-dynamic-indirection-downcast-classinterface) for full details.

### The owner (`T!`)

`T!` is a **move-only**, **nullable** indirection that carries **exclusive ownership** of a
dynamically allocated object.  It differs from the four observer types in several key ways:

| Property | `T*` (pointer) | `T!` (owner) |
|---|---|---|
| Nullable | yes | yes |
| Mutable binding | yes | yes (move only) |
| Owns the object | no | **yes** |
| Can `delete` object | no | **yes** |
| Copy semantics | copy address | **move** (source → null) |
| Auto-delete on scope exit | no | **yes** |

See [§7 — Owner (`!`)](#7-owner-) for full details.

**Grammar (full type suffix, including owner):**

```
TypeSuffix:
    '[' [ IntegerLiteral ] ']'   -- array (sized or unsized)
    | '!'                        -- owner (move-only, nullable, exclusive ownership)
    | '&'                        -- reference (immutable binding, non-null)
    | '+'                        -- link (mutable binding, non-null)
    | '?'                        -- view (immutable binding, nullable)
    | '*'                        -- pointer (mutable binding, nullable)
    | '#'                        -- drain (immutable binding, non-null, drain permission)
```

### Null literal type

The `null` keyword is a literal with a dedicated type, distinct from every other type
in the type system.  It represents a null pointer value — an indirection that points to
no object.

`null` is implicitly convertible to **nullable** indirection types: `T*`, `T?`, and `T!`.
It is **not** convertible to non-null types: `T&` (reference) and `T+` (link).

In a boolean context (`if`, `while`, `for`, `&&`, `||`, `!`), `null` converts to `false`.
When compared with `==` or `!=` against any indirection (including `T+` and `T?`), `null`
participates in address comparison.

See also: [Null literal](../expressions/literals.md#6-null-literal).

---

## 3. Reference (`&`)

A reference is an alias for an existing object. It acts exactly as the object itself.

**Syntax:** `T&`

**Properties:**

- Immutable binding — cannot be rebound after initialisation.
- Non-null — always refers to a valid object.
- Transparent — operations on a reference apply to the referenced object:
  `r = 42` assigns to the object, not to `r`.
- Taking the address of a reference with `&r` returns a link (`T+`) to the same object.

**Examples:**

```k
set(var: int&, val: int) {
    var = val;          // modifies the referenced object
}

test() : int {
    x : int = 10;
    r : int& = x;       // r is bound to x
    r = 42;             // assigns 42 to x through r
    return x;           // returns 42
}
```

**Constraints:**

1. **Mandatory initialisation** — must be initialised at declaration:
   ```k
   r : int&;           // ERROR: reference without initialiser
   ```
2. **Initialiser must be addressable** — the initialiser must be an lvalue (variable, parameter, struct member); a temporary or arithmetic result is rejected:
   ```k
   r : int& = 42;      // ERROR: 42 is not addressable
   r : int& = x + 1;   // ERROR: temporary
   ```
3. **Type must match exactly** — no implicit conversions when binding:
   ```k
   d : double = 3.14d;
   r : int& = d;       // ERROR: int& cannot refer to a double
   ```
4. **No rebind** — assigning through a reference modifies the object, not the binding:
   ```k
   x : int = 10;
   y : int = 20;
   r : int& = x;
   r = y;              // copies y's value into x; r is still bound to x
   ```
5. **No null** — there is no null reference.

---

## 4. Link (`+`)

A link is a **rebindable**, non-null address. It combines the non-null safety of a reference with the ability to be pointed at a different object later.

**Syntax:** `T+`

**Properties:**

- Mutable binding — can be rebound after initialisation using ` link = &y` or ` link = other_link`.
- Non-null — always points to a valid object; rebinding from a nullable source triggers a runtime null-check.
- Transparent on value operations — ` link = val` (where `val` is of type `T`) assigns to the linked object.
- Rebind on address operations — ` link = &y` or ` link = other_link` rebinds the link.

**Examples:**

```k
test() : int {
    x : int = 10;
    y : int = 20;
     link : int+ = &x;   //  link points to x
     link = 99;           // assigns 99 to x through  link (transparent)
     link = &y;           // REBIND:  link now points to y
    return *lnk;        // returns 20 (y's value)
}
```

**Dereference:** `*lnk` produces a reference (`T&`) to the linked object. No null-check is inserted (link is non-null).

**Member access:** `lnk->m` accesses member `m` of the linked struct. Equivalent to `(*lnk).m`.

**Constraints:**

1. **Mandatory initialisation** — must be initialised at declaration:
   ```k
    link : int+;         // ERROR: link without initialiser
   ```
2. **Initialiser must be an indirection** — must be initialised from a reference, link, view or pointer:
   ```k
    link : int+ = 42;    // ERROR: 42 is not an address
   ```
3. **Warning on nullable source** — if initialised or rebound from a `T?` or `T*`, a warning is emitted and a runtime null-check is inserted.

---

## 5. View (`?`)

A view is an **immutable binding** that may be null. Think of it as a non-rebindable raw pointer.

**Syntax:** `T?`

**Properties:**

- Immutable binding — cannot be rebound after initialisation. `view = &y` is a compile-time error.
- Nullable — may hold null.
- Requires explicit dereference — `*view` to access the object (with a runtime null-check).

**Examples:**

```k
test() : int {
    x : int = 42;
    view : int? = &x;    // view holds the address of x; cannot be changed later
    return *view;        // dereferences with null-check; returns 42
}

maybe_null() : int {
    view : int? = null;
    return *view;        // runtime error: throws NullDereferenceError
}
```

**Dereference:** `*view` inserts a runtime null-check. If null, a `NullDereferenceError` is thrown.

**Member access:** `view->m` accesses member `m` of the view struct, with null-check.

**Constraints:**

1. **Mandatory initialisation** — must be initialised at declaration:
   ```k
   view : int?;         // ERROR: view without initialiser
   ```
2. **No rebind** — any assignment to `view` after initialisation is a compile-time error:
   ```k
   view : int? = &x;
   view = &y;           // ERROR: view is immutable
   ```

---

## 6. Pointer (`*`)

A pointer holds the address of an object and can be reassigned to point to a different object (or null).

**Syntax:** `T*`

**Properties:**

- Mutable binding — can be rebound at any time.
- Nullable — may hold null.
- Requires explicit dereference — `*p` to access or assign the object.

**Examples:**

```k
test() : int {
    x : int = 10;
    y : int = 20;
    p : int* = &x;      // p points to x
    *p = 99;            // assigns 99 to x
    p = &y;             // rebind: p now points to y
    return *p;          // dereferences with null-check; returns 20
}
```

**Dereference:** `*p` inserts a runtime null-check. If null, a `NullDereferenceError` is thrown.

**Member access:** `p->m` accesses member `m` of the pointed-to struct, with null-check.

**Address-of:** `&p` yields a link (`T*+`) to the pointer variable itself (address of the pointer).

---

## 7. Owner (`!`)

An *owner* is a **move-only**, **nullable** indirection that holds the address of a
**dynamically allocated** object and is **solely responsible for its lifetime**.  Only an
owner can delete (destroy and free) the object it points to.

**Syntax:** `T!`

**Properties:**

- **Mutable binding** — an owner variable can be reassigned at any time.  Reassignment is
  always a *move*, not a copy.
- **Nullable** — may hold `null`; a null owner manages no object.
- **Exclusive ownership** — at most one `T!` variable points to a given dynamically
  allocated object at any time.
- **Move semantics** — assigning one owner to another *transfers* ownership; the source is
  set to `null`.  If the destination already held an object, that object is deleted first.
- **Automatic destruction** — when an owner variable goes out of scope while non-null, its
  object is automatically deleted (destructor called + `free` issued).
- **Observer-safe** — the four non-owner indirection types (`T&`, `T+`, `T?`, `T*`) may
  hold the address of the owned object; the owner retains exclusive responsibility for
  deletion.  These types are *non-owning observers* and must not outlive the owner.

**Default initialisation:**

An owner declared without an explicit initialiser is implicitly initialised to `null`:

```k
p : Foo!;             // OK: p is null
q : Foo! = null;      // identical
```

**Examples:**

```k
test() {
    obj : Foo! = new Foo(42);    // dynamic allocation; obj owns the Foo
    p   : Foo* = obj;            // observer pointer: raw address, no ownership
    ref : Foo& = *obj;           // observer reference: transparent alias
    // p and ref must not be used after obj is deleted
}   // obj goes out of scope → destructor called + memory freed
```

**Move semantics:**

Assignment between two owners always transfers ownership (implicit move).  The source owner
becomes `null` after the transfer, regardless of whether the destination had a previous
object.  If the destination was non-null, its previous object is deleted first:

```k
a : Foo! = new Foo(1);   // a owns Foo(1)
b : Foo!;                // b is null

b = a;                   // MOVE: a ← null; b now owns Foo(1)

c : Foo! = new Foo(2);   // c owns Foo(2)
b = c;                   // Foo(1) deleted first; c ← null; b now owns Foo(2)
```

**Assigning `null`:**

Assigning `null` to a non-null owner deletes the owned object and sets the owner to `null`.
Assigning `null` to an already-null owner is a no-op:

```k
p : Foo! = new Foo();
p = null;                // Foo deleted; p ← null
p = null;                // no-op
```

**Owner as function parameter or return type:**

When an owner is passed to a function parameter of owner type, or returned from a function,
ownership is transferred.  If a returned owner is not assigned to an owner variable, the
object is deleted immediately:

```k
make_foo() : Foo! { return new Foo(99); }   // caller receives ownership
consume(f : Foo!)  { /* f deleted on return if still non-null */ }

test() {
    obj : Foo! = make_foo();   // ownership transferred to obj
    consume(obj);              // MOVE: obj ← null; f owns Foo inside consume
    // obj is null here
    make_foo();                // Warning 0x0E05: Foo(99) deleted immediately
}
```

**Observer assignment (owner → non-owner):**

An owner may be assigned to a non-owner indirection type.  The address is copied but the
owner **retains ownership**.  The receiving type is a non-owning observer:

```k
owner : Foo! = new Foo(7);
obs   : Foo* = owner;          // raw address; owner still owns Foo
 link   : Foo+ = owner;          // non-null check inserted at binding
ref   : Foo& = *owner;         // reference (via dereference, with null-check)
```

> **Note:** passing an owner to a `Foo*` parameter passes the raw address only; it does
> **not** transfer ownership.  To transfer ownership, the parameter must be `Foo!`.

**Upcast and downcast:**

*Non-polymorphic types (primitives, arrays, `struct`):*

An owner of a non-polymorphic type may only be assigned to an owner of the **exact same
type**.  No implicit conversion is performed.
In particular, an owner of a derived `struct` cannot be converted to an owner of
a base `struct`, implicitly or explicitly, even if the base has offset zero.
This applies to initialization, assignment, arguments, returns and casts.
Structures carry no implicit metadata identifying the complete owned object or
its destructor. A derived struct owner may instead be borrowed as a base
reference or observer; that does not transfer ownership.

```k
struct Pt { x : int; y : int; }
a : Pt! = new Pt();
b : Pt! = a;          // OK: same type (move)
// c : int! = a;      // ERROR: Pt! cannot be converted to int!
struct Base {}
struct Derived : public Base {}
d : Derived! = new Derived();
// b : Base! = d;     // ERROR: struct owner upcast
view : Base* = d;     // OK: borrow; d still owns Derived
```

*Polymorphic types (`class`, `interface`) — static upcast (derived → base):*

An owner of a derived class can be implicitly assigned to an owner of a base class.  The
pointer is adjusted at compile time (GEP).  Ownership is transferred; the source becomes
`null`.

```k
class Animal { Animal() {} }
class Dog : public Animal { Dog() : Animal() {} }

d : Dog!    = new Dog();
a : Animal! = d;           // static upcast; d ← null; a owns the Dog
```

*Polymorphic types — dynamic downcast (base → derived):*

An owner of a base class or interface can be assigned to an owner of a derived class, but
this requires a runtime RTTI check.  A **compile-time Warning 0x0922** is always emitted.

| RTTI result | Effect |
|---|---|
| **Match** (object is actually `Derived`) | pointer adjusted (GEP); ownership transferred; source ← `null` |
| **No match** | owned object deleted (destructor + `free`); source ← `null`; destination ← `null` |

```k
a : Animal! = new Dog();  // a owns a Dog (stored as Animal!)
d : Dog!;                 // Warning 0x0922: dynamic owner downcast
d = a;                    // RTTI OK → a ← null; d owns Dog

a2 : Animal! = new Cat();
d2 : Dog!;                // Warning 0x0922
d2 = a2;                  // RTTI fail → Cat deleted; a2 ← null; d2 ← null
```

**Dereference and member access:**

| Expression | Result | Null-check |
|---|---|---|
| `*owner` | `T&` — reference to owned object | Yes — throws `NullDereferenceError` if null |
| `owner->m` | member `m` of owned object | Yes — throws `NullDereferenceError` if null |

**Constraints:**

1. An owner is **not copyable** — it can only be moved.  `T!` never appears as the source
   of a copy; any assignment of a `T!` to a `T!` variable is a move.
2. An explicit cast `(T!) expr` is not permitted — owner values may only be produced by
   `new` or transferred from another `T!` variable.
3. Observers derived from an owner **must not** be used after the owner has been moved or
   deleted (use-after-free is a programmer responsibility; no compile-time lifetime tracking
   is performed beyond the null-check on dereference).

**Internal representation:**

An owner variable is stored as a single pointer-sized slot (identical bit-width to `T*`).
Ownership semantics are enforced entirely at compile time; no runtime header or reference
count is added.

*See also:* [Dynamic Allocation — `new` and `delete`](../memory/new-delete.md)

---

## 8. Drain (`#`)

A drain is a **non-null**, **immutable-binding** indirection that additionally grants the
consumer *drain permission* — the right to steal the internal resources of the referenced
object.

**Syntax:** `T#`

**Properties:**

- Immutable binding — cannot be rebound after initialisation.
- Non-null — always refers to a valid object.
- Drain permission — the consumer may (optionally) appropriate the object's internal
  resources, leaving it in a valid default-like state.
- Transparent — operations on a drain apply to the referenced object (same as reference).

**Examples:**

```k
struct Buffer {
    data : int = 0;
    Buffer() {}
    Buffer(v : int) { data = v; }

    // Drain constructor — steals resources from 'other'
    Buffer(other : Buffer#) {
        data = other.data;
        other.data = 0;   // leave source in valid state
    }
}

test() : int {
    a : Buffer(42);
    b : Buffer(#a);       // drain constructor
    return b.data;        // 42
    // a.data is now 0
}
```

**Key rules:**

1. **Explicit drain required** — a reference (`T&`) is **not** implicitly convertible to a
   drain. The `#` operator must be used:
   ```k
   consume(v : int#) : int { return v; }
   x : int = 42;
   consume(x);    // ERROR: no implicit ref→drain
   consume(#x);   // OK: explicit drain
   ```
2. **Implicit to reference** — a drain is implicitly convertible to a reference (`T&`),
   link (`T+`), view (`T?`), or pointer (`T*`).
3. **Valid after drain** — after draining, the object must remain in a valid, reusable state
   (typically equivalent to default construction). No memory leaks are permitted.
4. **Const forbidden** — draining a const object is a compile-time error (draining may
   modify the source).
5. **Overload resolution** — when both reference and drain overloads exist, references
   prefer the reference overload and drains prefer the drain overload.
6. **Primitive no-op** — draining a primitive type is permitted but provides no benefit
   (a copy is always performed).
7. **Conversion to an aggregate value** — constructing a value from a drain
   selects a viable drain constructor when one matches; otherwise it uses a
   viable copy constructor. A selected deleted or inaccessible constructor is
   an error. The source must remain valid in either case.

**Mangling:** Drain types use the `D` modifier in mangled names (e.g. `Di` for `int#`).

---

## 9. Indirection operators

The following operators apply to all six indirection types (including owner and drain).

### Address-of (`&expr`)

Takes the address of an lvalue. The result type depends on the context:

- Applied to an ordinary variable or parameter of type `T`: produces `T+` (a link).
- Applied to a `T&` reference variable: produces `T+` (a link to the same object).

```k
x : int = 5;
 link : int+ = &x;     // address-of produces a link
```

> **Note:** In previous versions, `&expr` returned `T*`. It now returns `T+` (non-null address), which can be widened to `T*` or `T?` by implicit conversion.

### Dereference (`*expr`)

Yields a reference (`T&`) to the object at the address held by `expr`.

| Operand type | Null-check at runtime |
|---|---|
| `T+` | No (link is non-null) |
| `T?` | Yes — throws `NullDereferenceError` if null |
| `T*` | Yes — throws `NullDereferenceError` if null |
| `T&` | Not applicable (& is not dereferenceable by `*`) |

```k
p  : int* = &x;
 link : int+ = &x;
*p   = 42;           // null-check + assign
* link = 42;           // no null-check + assign
```

### Member-of-pointer (`expr->m`)

Accesses member `m` of the struct pointed to by `expr`. Equivalent to `(*expr).m`.

Inserts a runtime null-check for `T?` and `T*` operands.

```k
struct Point { x : int = 0; y : int = 0; }

test() : int {
    pt : Point();
    p  : Point* = &pt;
    return p->x + p->y;     // null-check then member access
}
```

---

## 9. Array types

An array type represents a fixed-size sequence of elements of the same type.
Arrays in K are **value types** — each array variable holds its own storage.

### 9.1 Internal representation

A sized array of type `T[N]` is represented internally as a struct:

```
{ uint32 count; T[N] data; }
```

* **`count`** (field 0) — number of elements (`N`), stored as a 32-bit unsigned integer.
  The maximum number of elements in a single array is 2³² − 1.
* **`data`** (field 1) — contiguous block of `N` elements of type `T`.

This layout is opaque to the programmer; it is specified here for documentation completeness.

---

### 9.2 Sized array value — `T[N]`

A sized array **value** variable declares and allocates a concrete array of `N` elements.

```
SizedArrayTypeSuffix:
    '[' IntegerLiteral ']'
```

**Examples:**

```k
arr : int[4];           // local array of 4 ints, zero-initialised
g   : double[100];      // global array of 100 doubles, zero-initialised
```

**Initialisation:**
- A sized array variable is **default-initialised** at its declaration: primitives are set to
  `0`; struct and class elements invoke their accessible default constructor in index order.
  Class elements are fully constructed before subsequent assignment or virtual dispatch.
  If an element constructor throws, only the successfully constructed prefix is destroyed,
  in reverse index order; an array whose declaration has not been reached is not destroyed.
- Fixed arrays of fixed arrays are default-initialised recursively, including
  struct/class members and globals. The last bracket is the outermost extent:
  `grid : Tracked[3][2]` contains two rows of three elements, so `grid.size == 2`
  and `grid[r].size == 3`. Struct/class leaves run their accessible default
  constructor in row-major index order, including through synthesized container
  constructors. Defaulted constructor parameters are evaluated for each leaf.
  If a leaf constructor throws, fully constructed leaves are destroyed in
  reverse order: the completed prefix of the current row, then earlier rows.
  The throwing leaf and unreached leaves are not destroyed. Each array's count
  describes its immediate elements, not the total number of leaves.
  A zero extent constructs no leaves and requires no default constructor.
  Otherwise a missing or inaccessible default constructor, or an abstract leaf
  class, is a compile error. Explicit uniform constructor arguments on an outer
  extent, such as `Tracked[2](5)[3]`, are not supported and are rejected.
- Explicit initialisation with a brace initializer list is supported:
  ```k
  arr : int[3] {1, 2, 3};           // each element explicitly initialised
  arr : int[5] {1, 1+1, 2+1, 2*2, 10/2};  // expressions are allowed
  arr : int[] {10, 20, 30};         // size inferred from the number of elements (3)
  arr : int[0] {};                  // empty array
  ```
- An empty slot in the list represents default construction:
  ```k
  arr : int[3] {1, , 3};            // element 1 is zero-initialised
  ```
  For an aggregate element type, an empty slot (or a trailing slot beyond the list) runs the
  default constructor, i.e. a constructor callable without arguments. An aggregate without any
  user-declared constructor is zero-initialised or uses its field defaults. If the aggregate
  declares constructors but none is callable without arguments, the omitted slot is a
  **compile error** (`0x0931`).
- If fewer elements are provided than the array size, remaining elements are default-initialised
  and a **warning** is emitted.
- If more elements are provided than the array size, a **compile error** is emitted.
- For aggregate element types, each element can be a constructor invocation:
  ```k
  arr : Point[3] { Point(1,2), Point(3,4), Point(5,6) };
  ```

**Lifetime:**
- An array's declared extent and type never change during its lifetime.
- The compiler allocates the full storage at the point of declaration.
- Runtime `size` reports the constructed prefix, normally the declared extent.
  Transferring a resource-bearing array empties its source prefix without changing
  its allocated storage. Assignment may reuse that storage and publishes the
  installed prefix while retaining any untouched live tail; it is not a resizing
  operation.

---

### 9.3 Sized array reference — `T[N]&`

A sized array **reference** is a reference that **owns a fresh copy** of the source array.
It is semantically equivalent to binding the alias name to a privately owned copy.

```
SizedArrayReferenceType:
    T '[' N ']' '&'
```

**Copy-initialisation rules:**

Let `dst : T[N]& = src` where `src` has type `T[M]` or `T[M]&`:

| Relationship | Elements copied | Remaining dest elements |
|---|---|---|
| dest.size ≤ src.size | first `N` elements of `src` | — |
| dest.size = src.size | all `N` elements | — |
| dest.size > src.size | all `M` elements of `src` | zero-initialised (primitives) / default-constructed (structs) |

**Constraints on `T[N]&`:**

1. **Mandatory initialisation** — An array reference must be initialised at its declaration:
   ```k
   r : int[4]&;          // ERROR: array reference without initialiser
   ```

2. **Initialiser must be an array reference (lvalue)** — The initialiser must be a sized array
   variable (or parameter); a bare value or non-array is rejected:
   ```k
   x : int = 5;
   r : int[4]& = x;      // ERROR: int is not an array
   ```

3. **Element types must match exactly** — The element type of source and destination must be
   identical; no implicit conversions between element types are applied:
   ```k
   src : double[4];
   r : int[4]& = src;    // ERROR: element type mismatch (double ≠ int)
   ```

4. **No rebind** — Once bound, the reference always refers to its own copy; it cannot be
   rebound to point to another array.

5. **No null** — An array reference is always bound to a valid array.

For fixed-array reference parameters and returns, `const` on the array or on its
immediate element slots makes those slots readonly. Binding preserves the fixed
extent and element type and must not discard slot constness. For an array of
addressers, slot constness is separate from the qualification of the referent.

---

### 9.4 Unsized array reference — `T[]` (= `T[]&`)

An unsized array type `T[]` is a reference to an array whose size is not known at the
declaration site.  It is exactly equivalent to `T[]&` (the explicit reference form).

```
UnsizedArrayRefType:
    T '[' ']'          -- canonical form; identical to T '[]' '&'
    | T '[' ']' '&'    -- explicit reference form; same representation
```

Both notations compile to the same internal representation: a pointer to a
`{ uint32 count; T[?] data; }` struct.

**Constraints:**
- All constraints that apply to `T[N]&` (mandatory initialisation, element type match, no
  rebind, no null) also apply to `T[]`.
- The size of the referenced array is determined at the binding site.

**Examples:**

```k
// Both declarations are identical:
a : int[];      // reference to int array of unknown size
b : int[]&;     // same — explicit & is optional but permitted
```

---

### 9.5 Array assignment

Assigning one array to another performs an **element-wise copy**.  The destination array
never changes its size.

| Relationship | Elements overwritten | Tail elements |
|---|---|---|
| dest.size ≤ src.size | first `dest.size` elements | unchanged |
| dest.size = src.size | all elements | — |
| dest.size > src.size | first `src.size` elements | unchanged |

> **Important:** Unlike initialisation via `T[N]&`, assignment does **not** zero-initialise
> or default-construct the tail elements of the destination.  Only the copied range is
> modified.

For union elements that require cleanup and are not statically move-only, assignment
must follow the whole-union copy rules. Each replaced alternative must be released
before copying, including an escaped default first alternative. An unconstructed source
must not cause an invented constructor or whole-object destructor call. The selected
copy constructor's access and exception rules apply as for scalar union assignment:
a deleted, inaccessible or missing selected constructor raises an unwinding `FatalError`.
If copying throws, the failing element is left unconstructed; the completed prefix
remains assigned and subsequent elements retain their previous values. The source is
not consumed, and self-assignment must have no effect.

For sized array values with non-union elements that need cleanup, assignment
prepares incoming values before replacing the destination's live elements:

- An ordinary lvalue source is copied into a temporary without consuming the
  source. If copying throws, the completed temporary prefix is destroyed and
  the destination remains unchanged. Copyability and copy-constructor access
  requirements still apply.
- A call result or array temporary transfers its values. A drained move-only
  source transfers its constructed prefix and becomes empty; a copyable
  drained source retains independent values. A later assignment may reuse the
  emptied storage. An exception after transfer does not restore the source.
- Incoming elements beyond the destination's declared extent are destroyed
  first, in reverse order. Each replaced live destination element is destroyed
  at its original address immediately before its incoming element is installed.
  Untouched live destination tails are retained; absent elements are not destroyed.
- If a replaced-element destructor throws, remaining replaced live elements
  are released and the complete incoming prefix is installed before the
  exception propagates. The destination publishes its resulting live prefix
  on both normal completion and this recovery path.
- Self-assignment, including a drain into the same array, performs no copies,
  transfers or destruction. Operand evaluation still occurs normally.

By-value array results (`T[N]`) follow the ordinary element copy/transfer
requirements. Returning a local array transfers its values; returning another
lvalue copies them. The result remains alive during consumption. An unconsumed
result is destroyed at the end of the full expression, including during unwind.
If return cleanup throws, the pending result is destroyed rather than exposed
to the caller. An unmarked lvalue array of move-only elements (e.g. owners) is
not copyable; use a drain (`#source`) or a temporary.

```k
a : int[3];
a[0] = 1; a[1] = 2; a[2] = 3;
b : int[3];
b = a;             // element-wise copy: b = {1, 2, 3}
a[0] = 99;         // does not affect b
```

---

### 9.6 Subscript operator

Elements are accessed via the subscript operator `[]`.

```k
arr[0] = 42;
x = arr[i];
```

The subscript operator works uniformly on arrays accessed through any indirection type:

| Left operand type | Description |
|-------------------|-------------|
| `T[N]` | Sized array value |
| `T[N]&` / `T[]&` | Reference to an array |
| `T[N]!` / `T[]!` | Owner of an array |
| `T[N]*` / `T[]*` | Pointer to an array |
| `T[N]+` / `T[]+` | Link to an array |
| `T[N]?` / `T[]?` | View to an array |

```k
arr : int[3]{10, 20, 30};
p : int[3]* = &arr;
p[1] = 42;           // subscript through pointer — modifies arr[1]
```

* Indices are zero-based.
* The index expression must be implicitly convertible to `unsigned int`.
* **Runtime bounds checking** is performed on every subscript access: the index
  is compared (unsigned) against the element count stored in the array header.
  An out-of-bounds access throws an `IndexOutOfBoundsError` (a `FatalError`).
  This exception can be caught but does not require a `throws` declaration.

---

### 9.7 Arrays of indirection types

An array's element type can itself be an indirection type.
This creates an array whose slots hold addresses (links, pointers, view references, or
owners) rather than plain values.

Type suffixes are applied **left-to-right**, so `int+[3]` is parsed as `(int+)[3]` — a
3-element array of links to `int`.

| Type expression | Meaning |
|-----------------|---------|
| `T+[N]`  | Array of `N` links to `T` |
| `T*[N]`  | Array of `N` pointers to `T` |
| `T?[N]`  | Array of `N` view to `T` |
| `T![N]`  | Array of `N` owners of `T` |

**Internal representation:**

An array of indirections has the standard array struct layout (§9.1).  Each element
slot stores an opaque pointer — all indirection types share the same LLVM
representation (`ptr`).

**Initialisation:**

Each element must be initialised with an expression whose type is compatible with the
element indirection type.  The `&` (address-of) operator produces a `T+` (link) which
is implicitly convertible to `T*`, `T?`, or `T+` (see §13.3).  Owners are initialised
with `new` expressions.

```k
a : int = 3;
b : int = 5;
c : int = 7;

// Array of links — elements initialised with &var (produces T+)
arr_ link : int+[] {&a, &b, &c};

// Array of pointers — links implicitly widened to pointers
arr_ptr : int*[] {&a, &b, &c};

// Array of view — links implicitly widened to view
arr_view : int?[] {&a, &b, &c};

// Array of owners — elements initialised with new expressions
arr_own : int![] {new int(10), new int(20), new int(30)};
```

**Access and dereference:**

The subscript operator returns a reference to the element, which is itself an
indirection.  To reach the underlying value, apply the dereference operator `*`:

```k
arr : int+[] {&a, &b, &c};
val : int = *arr[0];     // dereference the link at index 0 → 3
```

**Write-through:**

For mutable indirections (link `+`, pointer `*`, owner `!`), `*arr[i] = expr` modifies
the object pointed to by the indirection, not the indirection itself:

```k
arr : int+[] {&a, &b};
*arr[0] = 100;           // modifies 'a' to 100
*arr[1] = 200;           // modifies 'b' to 200
```

**Lifetime (owners):**

Each owner element must be individually `delete`d before the array goes out of scope,
or the owned objects will leak:

```k
arr : int![] {new int(1), new int(2), new int(3)};
// ... use arr ...
delete arr[0];
delete arr[1];
delete arr[2];
```

---


### 9.8 Virtual member `size`

Arrays expose a virtual read-only member **`size`** that returns the number of
elements as an `unsigned int` (32-bit unsigned integer).  The value is read from
field 0 of the underlying LLVM struct (see §9.1).

**Direct / reference access (`.`):**

```k
arr : int[5]{10, 20, 30, 40, 50};
sz : unsigned int = arr.size;   // 5
```

When the array is accessed through a reference (`&`), the `.` operator works
identically:

```k
get_size(a : int[3]&) : unsigned int {
    return a.size;
}
```

**Indirection access (`->`):**

When the array is accessed through a pointer (`*`), link (`+`), view (`?`),
or owner (`!`), the `->` operator is used:

```k
p : int[4]* = &arr;
sz : unsigned int = p->size;    // 4

o : int[3]! = new int[]{1, 2, 3};
sz2 : unsigned int = o->size;   // 3
```

**Usage in expressions:**

`size` returns a plain value (not a reference) and can be used in any
expression context — arithmetic, comparisons, function arguments, etc.:

```k
arr : int[4]{10, 20, 30, 40};
sum : int = 0;
i : unsigned int = 0u;
while (i < arr.size) {
    sum = sum + arr[i];
    i = i + 1u;
}
```

**Array of arrays:**

For nested arrays (e.g. arrays of links or owners to arrays), `.size` gives
the outer element count, while `->size` on an element gives the inner count:

```k
a : int[3]{1, 2, 3};
b : int[3]{4, 5, 6};
outer : int[3]+[]{&a, &b};
outer.size;            // 2 (outer array has 2 elements)
outer[0]->size;        // 3 (inner array has 3 elements)
```

> **Note:** `size` is the only virtual member currently available on arrays.
> Accessing any other member name on an array produces a compile-time error.

---


## 10. Struct types

A struct type is a user-defined composite type. See the [Structures](../structs/structs.md) reference for full details.

A struct type is referenced by name (simple or qualified).

```k
p : plop;               // variable of struct type 'plop'
r : plop&;              // reference to 'plop'
ptr : plop*;            // pointer to 'plop'
```

---

## 11. Callable types
A *callable type* describes a fat pointer `{fn_ptr, ctx_ptr}` that represents any invocable entity (free function, static member, bound method, functor, or lambda).
For full details, see [Callables](../functions/callables.md) and [Lambdas](../functions/lambdas.md).

### 11.1 Callable types and addressers
**Syntax:** `addresser '(' [ TypeList ] ')' [ ':' ReturnType ] [ 'throws' ThrowsList ]`

| Addresser | Name | Nullable | Rebindable | Description |
|-----------|------|----------|------------|-------------|
| `*(Params):Ret` | pointer | Yes | Yes | Nullable, rebindable callable |
| `?(Params):Ret` | view | Yes | No | Nullable, fixed view callable |
| `+(Params):Ret` | link | No | Yes | Non-null, rebindable callable |
| `&(Params):Ret` | reference | No | No | Non-null, immutable callable |
| `!(Params):Ret` | owner | No (null only after move) | move-only | Exclusive ownership of heap closure environment |

```k
add_one(x : int) : int { return x + 1; }
fp   : *(int):int = add_one;    // pointer callable
lnk  : +(int):int = add_one;    // link callable
ref  : &(int):int = add_one;    // reference callable
own  : !(int):int = [base = 10](x:int):int { return base + x; }; // owned callable
res  : int = own(32);          // call through callable -> 42
```

### 11.2 Member function reference types
A member function reference holds the unbound address of a non-static member function of a specific struct `T`.
**Syntax:** `T '::' qualifier '(' [ TypeList ] ')' [ ':' ReturnType ]`
The `T::` prefix identifies the struct. The implicit `this` parameter is **not** listed.
```k
struct Counter {
    value : int;
    add(x : int) : int { return value + x; }
}
mfp  : Counter::*(int):int = Counter::add;   // unbound pointer to Counter::add
c : Counter;
c.value = 40;
result : int = (c.*mfp)(2);    // calls c.add(2) -> 42
```
To call through an indirection (`*`, `?`, `+`), use `->*`:
```k
link : Counter+ = c;
result : int = (link->*mfp)(2);   // -> 42
```
See [Function References](../functions/function_references.md) for the full call syntax.
---
## 12. Type specifiers — grammar

Types appear in variable declarations, parameter declarations, and return type annotations.

### Grammar

```
TypeSpec:
    FundamentalTypeSpec { TypeSuffix }
    | QualifiedIdentifier { TypeSuffix }

FundamentalTypeSpec:
    'char'
    | [ 'unsigned' ] ( 'byte' | 'short' | 'int' | 'long' | 'float' | 'double' )
    | 'bool'

TypeSuffix:
    '[' [ IntegerLiteral ] ']'     -- array suffix (sized or unsized)
    | '!'                          -- owner (move-only, nullable, exclusive ownership)
    | '&'                          -- reference (immutable binding, non-null)
    | '+'                          -- link (mutable binding, non-null)
    | '?'                          -- view (immutable binding, nullable)
    | '*'                          -- pointer (mutable binding, nullable)
```

Suffixes may be chained: `int*` is a pointer to int; `int[4]` is a 4-element int array;
`int[4]&` is a reference to a 4-element int array.  An indirection suffix followed by
an array suffix creates an **array of indirections**: `int+[3]` is a 3-element array of
links to int (see §9.7).

Note: `T!` (owner) does **not** compose with further suffixes — `Foo!*` or `Foo!!` are not
valid type expressions.  An owner is always a top-level type suffix.
However, `T!` may appear as an array element type: `T![N]` is a valid array of `N` owners.

**Examples:**

```k
int
double
unsigned int
short*
int+
int?
int[4]
int[4]&
int+[3]         -- array of 3 links to int (see §9.7)
int*[5]         -- array of 5 pointers to int
int?[2]         -- array of 2 view to int
int![4]         -- array of 4 owners of int
plop&
plop+
plop*
plop!           -- owner of a dynamically allocated plop
plop+[3]        -- array of 3 links to plop
```

---

## 13. Implicit conversions

The compiler performs implicit type conversions in certain contexts (e.g., function call arguments, assignments):

### 13.1 Widening conversions (no data loss)

A narrower integer or float type is widened to a broader one automatically.

| From        | To                     |
|-------------|------------------------|
| `byte`      | `short`, `int`, `long` |
| `char`      | `unsigned int`, `long` |
| `short`     | `int`, `long`          |
| `int`       | `long`                 |
| `float`     | `double`               |
| integer     | `float` or `double`    |

### 13.2 Narrowing conversions (possible data loss)

Narrowing conversions are also accepted implicitly by the current compiler (e.g., passing an `int` where a `short` is expected). The programmer is responsible for ensuring correctness.

> **Note:** This behaviour may be tightened in future versions to require an explicit cast for narrowing conversions.

### 13.3 Static indirection upcast (aggregate types)

When the pointed-at type `Derived` inherits from `Base`, an indirection of type `T<Derived>` can be implicitly converted to an indirection of type `T<Base>`. This is a **static (compile-time) upcast** — the pointer is adjusted at compile time via a GEP instruction to point to the `Base` sub-object within the `Derived` object.

This applies to all four indirection types:

| Source                | Destination(s)           | Notes |
|-----------------------|--------------------------|-------|
| `Derived&`            | `Base&`                  | Only at construction (ref is immutable binding) |
| `Derived+`            | `Base+`                  | Init and rebind |
| `Derived+`            | `Base?`                  | Init only (link widened to view) |
| `Derived?`            | `Base?`                  | Only at construction (view is immutable binding) |
| `Derived*`            | `Base*`                  | Init and rebind |
| `Derived*` or `Derived+` | `Base+`               | Initialisation only (link is non-null; null-check inserted if source is nullable) |
| `Derived+`            | `Base*`                  | Init and rebind (link widened to pointer) |
| `Derived?` or `Derived*` | `Base*`               | Rebind |
| `Derived!` (owner)    | `Base*`, `Base+`, `Base?` | Borrow: the (adjusted) address is copied and ownership stays with the owner; a const referent never becomes mutable. Also applies to arguments. A null owner stays null for `Base*`/`Base?`; for `Base+` it throws `NullAssignationError` before the base address is computed |
| `Derived!` (owner lvalue or temporary) | `Base&`, `const Base&` | Borrow: the base subobject address is bound, ownership is neither transferred nor cleared; a `const Derived!` does not bind to a mutable `Base&` |

**Rules:**

1. `Base` must be a direct or transitive base class/struct/interface of `Derived`. The relationship is verified at compile time.
2. If the types have no inheritance relationship, a **compile-time error** is emitted (`0x0D0B` for links, `0x0D0E` for view, `0x0922` for pointers, `0x0D07` for references).
3. Rebind constraints are respected:
   - `ref` (`&`) and `view` (`?`) can only be bound at construction — no rebind (compile-time error).
   - `link` (`+`) and `ptr` (`*`) can be rebound at any time.
4. Null-safety is preserved:
   - Assigning a nullable source (ptr* or `view?`) to a non-null destination (`link+` or `ref&`) inserts a **runtime null-check** (throws `NullAssignationError` if null) and emits **warning 0x0C04**.
5. Transitive upcasts (e.g. `C*→A*` where `C→B→A`) are supported via chained GEP.
6. Virtual base upcasts are supported via the vbptr mechanism.
7. In overload resolution, an upcast that keeps the observer kind (`Derived+` → `Base+`, `Derived*` → `Base*`, `Derived?` → `Base?`) ranks above one that changes it (`Derived+` → `Base*`). An owner argument (`Derived!`, as an lvalue or an rvalue) is ranked in three tiers: first a borrow of its exact referent type (`Derived+`, `Derived?`, `Derived*`), then the base link/view upcast (`Base+`, `Base?`), then the base pointer upcast (`Base*`). Overloads on `Base+` and `Base*` therefore stay distinguishable for such arguments, `Base+` is chosen over `Base*`, and an exact `Derived*` overload is chosen over a `Base+` one. An empty owner passed to the selected `Base+` overload throws `NullAssignationError`, even when a `Base*` overload exists. Overload scores are coarse (the worst conversion among the arguments is compared): the base pointer upcast shares the rank of a primitive narrowing, and an exact borrow of a temporary owner shares the rank of an upcast-move to a `Base!` parameter, so such overload sets can be ambiguous. A borrow into a reference (`Derived!` → `Base&`) ranks below the observer upcasts, and an exact `Derived&` parameter always wins over a `Base&` one. An owner temporary passed as a call argument to a reference parameter is destroyed at the end of the full expression; the owner it borrows from is never moved. A temporary derived owner converted to a base reference anywhere else (variable initialiser, assignment, return, conditional operand) is rejected with error 0x0F08; bind it to an owner variable first.

**Cross-indirection widening (same pointed-at type):**

In addition to the aggregate upcasts above, the compiler performs implicit
cross-indirection widening when the pointed-at type is identical.  The following
conversions are safe because they either relax mutability or add nullability:

| Source   | Destination | Notes |
|----------|-------------|-------|
| `T+` (link) | `T*` (pointer) | Mutable→mutable; adds nullability |
| `T+` (link) | `T?` (view)  | Mutable→immutable; adds nullability |
| `ref<T>`    | `T+` (link)    | Immutable binding→mutable address (pointer values are identical in IR) |
| `ref<T>`    | `T?` (view)  | Immutable binding→immutable nullable address |

These conversions require no code at the LLVM IR level — all indirections are opaque
pointers (`ptr`); only the K-level type annotation changes.

This is particularly useful when initialising arrays of indirections (§9.7), where the
address-of operator `&` (which produces a link `T+`) can be used to fill arrays of
pointers, view, or links:

```k
a : int = 5;
arr_ptr : int*[] {&a};   // &a → int+ → int* (link widened to pointer)
arr_view : int?[] {&a};   // &a → int+ → int? (link widened to view)
```

```k
struct Animal {
    legs : int;
    Animal(n : int) : legs(n) {}
}
struct Dog : public Animal {
    name_hash : int;
    Dog(n : int) : Animal(n), name_hash(42) {}
}

use() {
    d : Dog(4);

    // ref: bind once at construction
    r : Animal& = d;         // OK: r sees d.legs = 4
    // r = d2;               // ERROR: ref cannot be rebound

    // lien: bind and rebind
    d2 : Dog(2);
     link : Animal+ = &d;      // OK
     link = &d2;               // rebind to d2

    //view: bind once (nullable)
    p : Animal? = &d;        // OK
    // p = &d2;              // ERROR: view cannot be rebound

    // ptr: bind and rebind (nullable)
    ptr : Animal* = &d;      // OK
    ptr = &d2;               // rebind OK
    ptr = null;              // OK: ptr can be null

    // Init lien from ptr (nullable → non-null: null-check inserted)
    dp : Dog* = &d;
    lnk2 : Animal+ = dp;    // Warning 0x0C04: null-check at runtime

    // Error: unrelated type
    // struct Cat { name_hash : int; Cat() : name_hash(0) {} }
    // c : Cat();
    // bad : Animal* = &c;   // ERROR 0x0922: Cat does not inherit from Animal
}
```

### 13.4 Dynamic indirection downcast (class/interface)

When a `Base*` (or `Base+`, `Base?`, `Base&`) indirection may actually point to a `Derived` object
at runtime, K allows assigning it to a `Derived*` (or `Derived+`, `Derived?`, `Derived&`).
This is a **dynamic (RTTI-based) downcast** — the compiler inserts a runtime type check.

**Applicability:**

| Applies to | Notes |
|------------|-------|
| `class` types | Yes — classes carry RTTI via their vtable |
| `interface` types | Yes — interfaces carry RTTI |
| `struct` types | **No** — structs have no vtable/RTTI; compile-time error |
| Primitive types | **No** |

**Semantics:**

1. At runtime, the most-derived object's RTTI metadata is checked for a compatible `Derived` subobject.
2. If found, the pointer is adjusted from its source subobject to the requested `Derived` subobject, and the result is assigned. The actual type may derive further from `Derived`.
3. On mismatch, ambiguity, or a null source, **null** is assigned to the target.
4. Null assigned to a **non-null** indirection (`link +` or `reference &`) immediately throws `NullCastError` (a `FatalError`).

**Binding rules (same as static upcast):**

| Target type | When allowed | Null-on-mismatch behaviour |
|-------------|--------------|---------------------------|
| `Derived&`  | Init only (immutable binding) | throws `NullCastError` (fatal, non-null) |
| `Derived+`  | Init only (immutable binding) | throws `NullCastError` (fatal, non-null) |
| `Derived?`  | Init only (immutable binding, nullable) | null assigned |
| `Derived*`  | Init and rebind | null assigned |

**Error conditions:**

| Situation | Result |
|-----------|--------|
| Source and target are unrelated classes | Compile error |
| Source or target is a `struct` type | Compile error |
| Rebinding a `ref` or `view` | Compile error |

**Examples:**

```k
class Base {
    public val : int;
    public Base(v : int) : val(v) {}
    public dummy() : int { return 0; }
}
class Derived : public Base {
    public extra : int;
    public Derived(v : int) : Base(v), extra(99) {}
    public get_extra() : int { return extra; }
}

get_extra_fn(d : Derived&) : int { return d.get_extra(); }

test() : int {
    d  : Derived(42);
    bp : Base*    = &d;          // static upcast: Base* pointing at a Derived object

    // ptr — nullable, null on mismatch
    dp : Derived* = bp;          // dynamic downcast; dp non-null if RTTI matches
    // *dp crashes if dp is null

    // view — nullable, null on mismatch  
    pp : Derived? = bp;          // same as ptr but immutable binding

    //  link — non-null; throws NullCastError if RTTI mismatches
    dl : Derived+ = bp;          // throws NullCastError if bp does not point to Derived

    // ref — non-null; throws NullCastError if RTTI mismatches
    dr : Derived& = d;           // ref<Base> bound to d
    // dr2 : Derived& = br;      // would trap if br does not point to a Derived

    return get_extra_fn(*dp);    // → 99
}
```

**Transitive hierarchies:**

Dynamic downcast works through any depth of inheritance:

```k
// C → B → A: ptr<C> from ptr<A>
ap : A* = &c_obj;
cp : C* = ap;    // RTTI check: succeeds if the object has a compatible C subobject
```

**Interface downcast:**

A `ptr<IBase>` can be dynamically downcast to `ptr<Derived>` where `Derived` implements `IBase`:

```k
ip : IBase* = &d;    // static upcast to interface
dp : Derived* = ip;  // dynamic downcast via RTTI
```

---

### 13.5 Owner upcast and downcast

The rules for assigning between owner types depend on whether the pointed type is
*polymorphic* (`class` or `interface`) or *non-polymorphic* (primitive, array, `struct`).

#### Non-polymorphic types

An owner may only be assigned to an owner of the **exact same type**:

| Source | Destination | Result |
|---|---|---|
| `T!` | `T!` | OK — implicit move |
| `T!` | `U!` (U ≠ T) | **Compile error** |

This includes explicit casts from an owner of a derived struct to an owner of
its base, regardless of the base offset. Non-owning base references and
observers remain available without transferring ownership.

#### Polymorphic types — static upcast (derived → base)

When `Derived` inherits from `Base` (`class` or `interface` only), a `Derived!` can be
implicitly assigned to a `Base!`.  The pointer is adjusted at compile time (GEP).
Ownership is transferred; the source becomes `null`.

No warning is emitted — the relationship is verified at compile time.

```k
class Animal { Animal() {} }
class Dog : public Animal { Dog() : Animal() {} }

d : Dog!    = new Dog();
a : Animal! = d;           // static upcast; d ← null; a owns the Dog
```

#### Polymorphic types — dynamic downcast (base → derived)

When a `Base!` is assigned to a `Derived!`, a runtime RTTI check is required.  The compiler
always emits **Warning 0x0922** for such assignments.

Behaviour at runtime:

| RTTI result | Effect on source | Effect on destination |
|---|---|---|
| **Match** | source ← `null` | destination receives ownership; pointer adjusted (GEP) |
| **No match** | owned object deleted (destructor + `free`); source ← `null` | destination ← `null` |

```k
class Animal { Animal() {} }
class Dog    : public Animal { Dog()    : Animal() {} }
class Cat    : public Animal { Cat()    : Animal() {} }

a  : Animal! = new Dog();
d  : Dog!;                  // Warning 0x0922: dynamic owner downcast
d  = a;                     // RTTI OK: Dog → a ← null; d owns Dog

a2 : Animal! = new Cat();
d2 : Dog!;                  // Warning 0x0922
d2 = a2;                    // RTTI fail: Cat deleted; a2 ← null; d2 ← null
```

An explicit owner-to-observer downcast or supported class/interface cross-cast
borrows the object and performs the usual checked RTTI lookup. It must not
consume, clear or destroy the source owner, whether the cast succeeds or fails.
A mismatch yields null for `T*`/`T?` and throws `NullCastError` for `T+`/`T&`.

```k
a : Animal! = new Dog();
d : Dog* = (Dog*) a;  // adjusted observer; a still owns the Dog
c : Cat* = (Cat*) a;  // null; a is unchanged
```

---

### 13.6 Explicit cast

A C-style cast converts an expression to a named type:

```k
x : int = (int) someDouble;
```

**Grammar:**

```
CastExpr:
    '(' TypeSpec ')' CastExpr
```

#### 13.6.1 Explicit cast for primitive types

The standard numeric conversion rules apply (truncation, sign extension, float↔int, etc.).  
See §13.1 and §13.2 for widening and narrowing rules.

```k
d : double = 3.99d;
i : int = (int) d;          // truncates to 3
b : byte = (byte) largeInt; // narrow
```

#### 13.6.2 Explicit cast for indirection types (ref /  link / view / ptr)

An explicit cast may be applied to any observer indirection type.  
Two cases are distinguished based on the direction of the cast:

**A. Explicit static upcast (Derived→Base)**

When the cast target type is a *base* of the expression's pointed type, the cast is a **static (compile-time) GEP upcast** — identical to the implicit upcast (§13.3).

Allowed source → target combinations:

| Source expression type        | Explicit cast target | Notes |
|-------------------------------|----------------------|-------|
| `ptr<Derived>`                | `(Base*)`            | GEP to base subobject |
| `lnk<Derived>`                | `(Base+)`            | GEP to base subobject |
| `view<Derived>`                | `(Base?)`            | GEP to base subobject |
| `ref<Derived>` (via variable) | `(Base&)`            | GEP to base subobject |
| `lnk<Derived>`                | `(Base*)`            | Cross-kind: GEP; result is nullable |
| `view<Derived>`                | `(Base*)`            | Cross-kind: GEP; result is nullable |
| `ptr<Derived>`                | `(Base+)`            | Cross-kind: GEP; note: ptr is nullable but ~ is non-null (null-check inserted) |

```k
struct Base { val : int; Base(v : int) : val(v) {} }
struct Derived : public Base { extra : int; Derived(v : int) : Base(v), extra(0) {} }

d  : Derived(42);
pd : Derived* = &d;
pb : Base* = (Base*) pd;    // explicit static upcast: GEP
lb : Base+ = (Base+) pd;    // cross-kind with null-check
```

**B. Explicit dynamic downcast (Base→Derived)**

When the cast target type is a *derived class* (or interface implementor) of the expression's pointed type, the cast is a **dynamic (RTTI) downcast** — identical to the implicit dynamic downcast (§13.4).

Explicit checked casts also permit class/interface and sibling-interface
cross-casts without a static inheritance relationship. The actual object must
contain a compatible target subobject; otherwise nullable casts produce null
and non-null casts throw `NullCastError`. Such casts must not remove pointee
constness. See [Interface cross-casts](../structs/inheritance.md#dynamic-indirection-downcast-classinterface-only)
for successful and failed examples.

An explicit owner-to-owner cast transfers ownership when the conversion is
permitted. It does not permit a derived-struct owner to become a base-struct
owner.

Applies only to `class` and `interface` types. **Not allowed for `struct` types** (no RTTI).

| Source expression type | Explicit cast target | Null-on-mismatch behaviour |
|------------------------|----------------------|---------------------------|
| `ptr<Base>`            | `(Derived*)`         | null assigned |
| `ptr<Base>`            | `(Derived?)`         | null assigned |
| `ptr<Base>`            | `(Derived+)`         | throws `NullCastError` (fatal) |
| `lnk<Base>`            | `(Derived+)`         | throws `NullCastError` (fatal) |
| `lnk<Base>`            | `(Derived*)`         | null assigned |
| `ref<Base>`            | `(Derived&)`         | throws `NullCastError` (fatal) |

```k
class Base {
    public val : int;
    public Base(v : int) : val(v) {}
    public dummy() : int { return 0; }
}
class Derived : public Base {
    public extra : int;
    public Derived(v : int) : Base(v), extra(99) {}
    public get_extra() : int { return extra; }
}

get_fn(d : Derived&) : int { return d.get_extra(); }

test() : int {
    d  : Derived(42);
    bp : Base* = &d;          // static upcast

    dp  : Derived* = (Derived*) bp;   // explicit downcast — null if RTTI fails
    dl  : Derived+ = (Derived+) bp;   // explicit downcast — fatal if RTTI fails
    dp2 : Derived? = (Derived?) bp;   // explicit downcast — null if RTTI fails

    return get_fn(*dp);    // → 99 (if dp is non-null)
}
```

**C. Error conditions**

| Situation | Result |
|-----------|--------|
| Source and target have no supported static or dynamic conversion | Compile error `0x0922` |
| Target is a `struct` type and source is derived class (no RTTI) | Compile error `0x0922` |
| Ref source and target have no inheritance relationship | Compile error `0x0D07` |
| Target type name cannot be resolved | Compile error `0x0901` |

#### 13.6.3 Implicit cast in function call arguments

When a function expects a `Base*`, `Base+`, `Base?`, or `Base&` parameter, and the caller passes a `Derived*`, `Derived+`, `Derived?`, or `Derived&` expression, the compiler automatically inserts a **static upcast** — no explicit cast syntax is needed. An owner lvalue `Derived!` likewise binds to `Base*`, `Base+` or `Base?` parameters without being consumed. A null owner passed to a `Base+` parameter throws `NullAssignationError`; a `Base*` or `Base?` parameter receives null.

```k
get_val(p : Base*) : int { return p->val; }

test() : int {
    d : Derived(66);
    pd : Derived* = &d;
    return get_val(pd);    // implicit upcast: ptr<Derived> → ptr<Base>
}
```

This also works for `ref<ptr<Derived>>` when the parameter expects `ptr<Base>` — the reference is automatically loaded and the pointer is upcast.

### 13.7 Implicit indirection-to-bool conversion

Indirection types — `T*`, `T+`, `T?`, `T!` — and the `null` literal are implicitly
convertible to `bool` wherever a boolean is expected:

| Source | Result |
|---|---|
| Non-null `T*`, `T+`, `T?`, `T!` | `true` |
| Null `T*`, `T?`, `T!` | `false` |
| `null` literal | `false` |

This applies in `if`/`while`/`for` conditions, logical operators (`&&`, `||`, `!`),
and any other `adapt_type(expr, bool)` context.

References (`T&`) are **not** implicitly convertible to `bool` — they can never be null.

```k
p : int* = get_ptr();
if (p) { val : int = *p; }   // p is non-null → true
if (!p) { /* null */ }        // !p → p == null
```

See also: [Logical operators — implicit boolean conversion](../expressions/binary.md#implicit-boolean-conversion-for-indirection-types).

---


## 14. Const-ness

The `const` qualifier marks a variable or parameter as **immutable after construction**.
Const-ness is a **compile-time** property only; it has no impact on the generated IR code.

---

### 14.1 Const variables and parameters

The `const` keyword is a **declaration specifier** placed before the variable name, or a **type qualifier** placed before the base type in the type specifier, or both. All three forms are **semantically identical**:

```k
const x   : int = 42;       // const as specifier
y         : const int = 42; // const as type qualifier
const z   : const int = 42; // both — identical to the two above
```

Similarly for parameters:

```k
f(const n : int) : int { return n; }   // specifier form
f(n : const int) : int { return n; }   // type qualifier form — identical
f(const n : const int) : int { return n; } // both forms — identical
```

For indirection types, the `const` qualifier always applies to the **pointed-at object**, whether it is specified via the variable specifier or via the type:

```k
const  link : int+  = &x;  // "const  link : int+"   → link to const int
 link : const int+  = &x;  // " link : const int+"   → link to const int — identical
const  link : const int+ = &x; // both — identical
```

A `const` variable/parameter:
- **must** be initialised at its declaration (or at construction for parameters).
- **cannot** be assigned after initialisation.
- **cannot** be incremented or decremented (`++`, `--`, prefix or postfix).

```k
const x : int = 5;
x = 6;   // Error: cannot assign to a const variable
x++;     // Error: cannot apply '++' to a const variable
```

---

### 14.2 Const type qualifier in type specifiers

`const` can appear as a **type qualifier** directly before the base type in any type specifier.
This is equivalent to placing `const` as a variable specifier (see §14.1).

```k
x   : int      = 10;
cp  : const int* = &x;    // pointer to const int — the pointed value cannot be modified
 link : const int+ = &x;   // link to const int
```

The full grammar for type specifiers with `const`:

```
TypeSpec:
    'const' BaseTypeSpec { TypeSuffix }   -- const applied to the base type
    BaseTypeSpec { TypeSuffix }

BaseTypeSpec:
    FundamentalType
    QualifiedIdentifier
```

`const int*` means **pointer to const int**: the pointer itself can be rebound, but the object
pointed to cannot be modified through it.

> **Note:** `const` always applies to the **base type** that follows it — before any indirection
> suffixes (`*`, `+`, `?`, `&`). It is not possible to write a "const pointer" (i.e. a pointer
> whose binding is immutable); for that, use a view (`?`) or reference (`&`).

The three forms of a const pointer declaration are all equivalent:

```k
const p  : int* = &x;         // specifier form
p : const int*   = &x;         // type qualifier form
const p : const int* = &x;     // both — all three mean "pointer to const int"
```

---

### 14.3 Const and indirection types

For all four indirection kinds, `const` applies to the **pointed-at object**, not to the pointer/reference/link/view itself:

| Indirection type  | Mutable binding? | Pointed value mutable? |
|-------------------|-----------------|------------------------|
| `T&`              | no (always immutable) | yes |
| `const T&`        | no              | no  |
| `T+`              | yes (rebindable)| yes |
| `const T+`        | yes (rebindable)| no  |
| `T?`              | no (immutable)  | yes |
| `const T?`        | no              | no  |
| `T*`              | yes             | yes |
| `const T*`        | yes             | no  |

> Immutable-binding indirections (references `&` and view `?`) are not further constrained by `const`
> on the binding itself (they are already immutable by design), but `const` still restricts modifications
> to the pointed object.

Reading an observer field through a const aggregate is different from declaring
the field with a const pointee. The aggregate freezes the **stored binding**:
it must not be rebound or exposed through a writable alias. Loading a pointer,
link, or view field by value removes only this binding restriction; it does not
add or remove `const` on the pointed-at object.

---

### 14.4 Const pointer/link compatibility rules

A `const T*` (or `const T+`) **can** be initialised or assigned from a `T*` (or `T+`) — this is a safe widening:

```k
x  : int  = 5;
p  : int* = &x;
cp : const int* = p;  // OK — widening: mutable → const
```

The same widening applies after loading an observer field from a const aggregate,
including when passing it to a by-value parameter:

```k
struct Box {
    native : int* = null;
}
read(value : const int*) {}
inspect(box : const Box&) {
    read(box.native);       // OK: load int*, then widen to const int*
    // box.native = null;  // Error: the stored binding is read-only
}
```

These rules do not permit recursive pointer covariance: `T**` must not convert
to `const T**`.

The reverse is **forbidden** — assigning a `const T*` to a `T*` would allow modification of a const object:

```k
cp : const int* = &x;
p  : int* = cp;   // Error: cannot assign pointer-to-const to pointer-to-mutable
```

Similarly for links:

```k
c link : const int+ = &x;
 link  : int+ = clnk;   // Error: cannot initialise link-to-mutable from link-to-const
```

A const variable can only be addressed or referenced by a const indirection:

```k
const x : int = 42;
 link  : int+       = &x;  // Error: '&x' has type 'const int+'; cannot bind to mutable link
c link : const int+ = &x;  // OK
```

---

### 14.5 Const and function overloading

`const` on a **by-value** parameter is part of the function's implementation contract (the caller's type is unaffected).
Two functions differing only in the `const`-ness of a by-value parameter are **ambiguous** at the call site:

```k
pick(n : int) : int       { return 1; }
pick(const n : int) : int { return 2; }

pick(0);  // Error: ambiguous — both overloads are equally viable
```

Their **mangled names** are distinct (the `const` modifier `K` is emitted in the parameter encoding),
so the two definitions can coexist as separate symbols, but resolution from a call with a plain `int`
argument is rejected as ambiguous.

---

### 14.6 Name mangling

The const qualifier is encoded in the mangled symbol name using the modifier prefix **`K`**:

| Source type | Mangling |
|-------------|----------|
| `int`       | `i`      |
| `const int` | `Ki`     |
| `int*`      | `Pi`     |
| `const int*`| `PKi`    |
| `int+`      | `Li`     |
| `const int+`| `LKi`    |

A function `f(const n : int) : int` has its parameter encoded as `Ki` instead of `i`.

---

### 14.7 Const member functions

A member function declared with the `const` specifier receives its implicit `this` parameter as a **const reference** (`const Struct&`) instead of a mutable reference.

Inside a const member function:
- All fields (direct and inherited) have read-only stored bindings. For pointer,
  link, and view fields, this does not make the pointee const; their values may
  be passed to compatible by-value observer parameters, preserving pointee const.
- Only other const member functions may be called on `this`.
- `++` / `--` on any field is a compile-time error.

```k
struct Point {
    x : int;
    y : int;
    Point(a : int, b : int) : x(a), y(b) {}

    const sum() : int { return this.x + this.y; }  // OK: reads only
    // scale(f : int) called on a const Point → ERROR
}
```

A const member function can be called on both mutable **and** const objects/references.  
A mutable member function can only be called on mutable objects.

> `const` and `static` are incompatible on a member function: static functions have no `this` and the combination is a compile-time error.

#### Const/mutable overloading (classes)

In a **class**, a `const` and a mutable method may share the same name (overloaded on receiver constness).  
The mutable overload is selected on mutable receivers; the const overload is selected on const receivers:

```k
class C {
    public x : int;
    C() : x(5) {}
    get() : int       { return this.x; }       // mutable overload
    const get() : int { return this.x + 100; } // const overload
}
// mutable receiver → get() = 5
// const receiver   → const get() = 105
```

A mutable method in a derived class does **not** override a const base method — they occupy distinct vtable slots.

See [Structures — §12](../structs/structs.md#12-const-member-functions) and [Classes — §13](../structs/classes.md#13-const-member-functions-in-classes) for full details.

---

### 14.8 Const structs

A struct declared `const` ensures that **all** non-static member functions are treated as const.
Constructors and destructors are exempt.

A non-static member function that is **not** explicitly declared `const` inside a const struct is **automatically promoted to const** at compile time. A `Warning 30010` is emitted to signal the implicit promotion — add `const` explicitly to the declaration to suppress it.

```k
const struct ReadOnly {
    x : int;
    ReadOnly(v : int) : x(v) {}
    const get() : int { return this.x; }         // explicit const — no warning
    also_get() : int { return this.x; }          // Warning 30010: promoted to const
}
```

Inheritance rules:
- A `const` struct may only inherit from other `const` structs.
- A mutable struct may inherit from a `const` struct; inherited const methods remain const.

See [Structures — §13](../structs/structs.md#13-const-structs) for full details.

---

## 15. Enumeration types

An **enumeration type** (`enum`) is a named nominal type backed by a
primitive integer.  It defines a closed set of named constants.

```k
enum Color { RED = 0; GREEN = 1; BLUE = 2 default; };
```

Enum types participate in the type system as distinct types:

- **Implicit conversion** from / to the underlying primitive integer is
  allowed (widening weight).
- **Comparison operators** (`==`, `!=`, `<`, `>`, `<=`, `>=`) are supported
  and follow the rules of the underlying integer type.
- At the LLVM IR level an enum value is represented identically to its
  underlying primitive integer — there is no runtime overhead.

The underlying type is automatically chosen as the smallest primitive
integer that can represent all declared values.

For full details see [Enumerations](../enums/enums.md).

---

*See also:* [Keywords](keywords.md) · [Expressions](../expressions/expressions.md) · [Statements](../statements/statements.md) · [Structures](../structs/structs.md) · [Enumerations](../enums/enums.md)
