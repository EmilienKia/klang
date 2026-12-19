# Inheritance
Both `struct` and `class` support single and multiple inheritance.
The key difference: **only `class` supports virtual dispatch and virtual base classes**.
An `interface` may only inherit from other interfaces.

## struct inheritance — pure aggregation
A `struct` has no vtable and no virtual dispatch. Calling through a base reference always calls Base's own implementation.
| Rule | Result |
|------|--------|
| `struct : public struct` | Allowed |
| `struct : public class` | Error 30035 — forbidden |
| `struct : public interface` | Error 30035 — forbidden |

## class inheritance — virtual dispatch
Every non-static, non-private class method is automatically virtual. Dispatch through a base reference calls the most-derived override.

All class bases are **implicitly virtual** — there is no `virtual` keyword in the base clause.
This ensures diamond-safe inheritance automatically (only one shared copy of each base in a diamond).

| Rule | Result |
|------|--------|
| `class : public class` | Allowed (base is implicitly virtual) |
| `class : public interface` | Allowed — class implements the interface |
| `class : public struct` | Error 30035 — forbidden |

## interface inheritance
An interface may inherit from other interfaces, creating a sub-interface that accumulates method contracts.
| Rule | Result |
|------|--------|
| `interface : public interface` | Allowed |
| `interface : public class` | Error — forbidden |
| `interface : public struct` | Error — forbidden |

*See also:* [Interfaces](interfaces.md)

## Diamond — struct (two independent copies)
A struct diamond creates **two independent** base sub-objects (no sharing).

## Diamond — class (one shared virtual base)
Because all class bases are implicitly virtual, a class diamond always creates **one** shared copy
of the common base in the most-derived class.
The most-derived class is responsible for constructing and destructing the shared base (exactly once).

### Lifetime of shared virtual bases
Every class owns the storage of each virtual base of its inheritance closure. An object built on
its own (on the stack, on the heap or as a member) therefore always holds a complete, persistent
copy of its shared bases; classes that derive from virtual bases have a correspondingly larger layout.

- The shared base must be constructed **once**, by the constructor of the most-derived class, before
  any non-virtual base. The most-derived class's own base initializer selects the constructor and its
  arguments; a base without an explicit initializer is default-constructed. Initializers written in
  an intermediate class are not used when that class is a base of a larger object.
- When a shared base depends on another shared base, the base depended upon must be constructed first.
- The links to the shared bases must be in place before their constructors run. Construction
  retains constructor-phase virtual dispatch; the complete object's virtual tables are finalized
  after its base-object construction succeeds.
- Destruction reverses construction: the destructor body runs, then members and non-virtual bases
  are destroyed, then the shared bases in the reverse order of construction. Each shared base must
  be destroyed exactly once, including while an exception unwinds a partially constructed or
  partially destroyed object.
- A copy owns its own shared bases and must never alias the storage of its source.

```k
class Base { public n : int; Base(v : int) : n(v) {} ~Base() {} }
class Leaf : public Base { Leaf() : Base(73) {} }
class Sibling : public Base { Sibling() : Base(1) {} }
class Diamond : public Leaf, public Sibling { Diamond() : Base(5) {} }

main() : int {
    leaf : Leaf;       // Base constructed once with 73, destroyed once at scope exit
    d : Diamond;       // one Base, constructed with 5; Leaf's and Sibling's initializers are ignored
    return 0;
}
```

An intermediate class used as a base of a larger object never constructs or destroys the shared
bases itself.

## Cross-inheritance is forbidden
struct may only inherit from struct; class only from class or interface; interface only from interface. Mixing otherwise is Error 30035.

## final and const rules
- A `final` struct/class/interface cannot be used as a base (Error 30012).
- A `const struct` may only inherit from other `const struct`s (Error 30033).
- A mutable struct may inherit from a `const struct`.

## Static indirection upcast

When `Derived` inherits from `Base`, an indirection (`&`, `+`, `?`, `*`) to `Derived` can be
implicitly assigned to an indirection to `Base`. The compiler inserts a compile-time GEP
adjustment to address the `Base` sub-object within the `Derived` object.

```k
struct Animal { legs : int; Animal(n : int) : legs(n) {} }
struct Dog : public Animal { Dog(n : int) : Animal(n) {} }

use() {
    d : Dog(4);

    r   : Animal& = d;      // ref<Base> — immutable binding
    lnk : Animal+ = &d;     // lien<Base> — mutable binding
    p   : Animal? = &d;     // view<Base>  — immutable binding, nullable
    ptr : Animal* = &d;     // ptr<Base>  — mutable binding, nullable

    // Rebind (link and ptr only):
    d2 : Dog(2);
    lnk = &d2;     // OK: link can rebind
    ptr = &d2;     // OK: ptr can rebind
    // r = d2;     // ERROR: ref cannot rebind
    // p = &d2;    // ERROR: view cannot rebind
}
```

**Rules and error codes:**

| Situation | Result |
|-----------|--------|
| `Derived&` → `Base&` (init) | OK — compile-time GEP |
| `Derived+` → `Base+` (init or rebind) | OK |
| `Derived?` → `Base?` (init) | OK |
| `Derived*` → `Base*` (init or rebind) | OK |
| Nullable source (`?` or `*`) → non-null target (`+` or `&`) | Warning 0x0C04 + runtime null-check |
| Types have no inheritance relationship | Compile error (0x0D07 / 0x0D0B / 0x0D0E / 0x0922) |
| Rebinding an immutable indirection (`ref`, `view`) | Compile error |

*See also:* [Types — §11.3](../basic/types.md#113-static-indirection-upcast-aggregate-types)

---

## Dynamic indirection downcast (class/interface only)

When a `Base*` (or `Base+`, `Base?`, `Base&`) indirection may point at a `Derived` object at
runtime, K allows assigning it to a `Derived*` (or `Derived+`, `Derived?`, `Derived&`) via a
**runtime RTTI check**.

This applies **only to `class` and `interface` types** — structs have no vtable/RTTI and
attempting a dynamic downcast on struct pointers is a **compile-time error**.

**Semantics:**

1. The runtime identifies the most-derived object from the source subobject's vtable.
2. It checks for a compatible `Derived` subobject in that object's RTTI metadata.
3. On match: the pointer is adjusted to the requested subobject; the result is assigned.
   The most-derived type may itself derive from `Derived`.
4. On mismatch, an ambiguous conversion, or a null source: **null** is assigned.
5. Null assigned to a non-null target (`+` or `&`) immediately throws `NullCastError` (a `FatalError`).

**Binding constraints:**

| Target type | When allowed | On RTTI mismatch |
|-------------|--------------|-----------------|
| `Derived&`  | Init only (immutable binding) | throws `NullCastError` |
| `Derived+`  | Init only (non-null link) | throws `NullCastError` |
| `Derived?`  | Init only (nullable view) | null assigned |
| `Derived*`  | Init and rebind (nullable ptr) | null assigned |

**Examples:**

```k
class Animal {
    public Animal(v : int) : name_code(v) {}
    public speak() : int { return name_code; }
    public name_code : int;
}
class Dog : public Animal {
    public Dog(v : int) : Animal(v), tricks(v * 2) {}
    public speak() : int { return tricks; }
    public get_tricks() : int { return tricks; }
    public tricks : int;
}

tricks_fn(d : Dog&) : int { return d.get_tricks(); }

test() : int {
    d   : Dog(7);
    al  : Animal+ = &d;      // static upcast to Animal+
    dl  : Dog+    = al;      // dynamic downcast; traps if RTTI mismatches
    return tricks_fn(*dl);   // → 14
}
```

**Transitive downcast** (e.g. `ptr<C>` from `ptr<A>` where `C→B→A`) is fully supported:
the runtime uses the most-derived object's subobject offsets to adjust the source pointer.

**Interface downcast:**

A pointer to an interface can be dynamically downcast to a pointer to a concrete implementing class:

```k
interface IBase { get_val() : int; }
class Derived : public IBase {
    public val : int;
    public Derived(v : int) : val(v) {}
    public get_val() : int { return val; }
}

test() : int {
    d  : Derived(21);
    ip : IBase*   = &d;      // static upcast to IBase*
    dp : Derived* = ip;      // dynamic downcast via RTTI → non-null
    return dp->get_val();    // → 21 (if supported)
}
```

**Interface cross-cast:**

An explicit cast may convert between sibling interfaces, or between a class
and an interface without a static inheritance relationship. It succeeds only
when the most-derived object contains a compatible target subobject. A
nullable target receives null on failure; a non-null target throws
`NullCastError`. Casting must not remove pointee constness.

```k
interface Readable { read() : int; }
interface Writable { write() : int; }
class Buffer : public Readable, public Writable {
    public Buffer() {}
    public read() : int { return 1; }
    public write() : int { return 2; }
}
class ReadOnly : public Readable {
    public ReadOnly() {}
    public read() : int { return 1; }
}

testCrossCast() : bool {
    buffer : Buffer;
    source : Readable* = &buffer;
    target : Writable* = (Writable*) source; // Compatible secondary interface.
    readOnly : ReadOnly;
    incompatible : Readable* = &readOnly;
    missing : Writable* = (Writable*) incompatible; // Null: no Writable subobject.
    return target != null && missing == null;
}
```

*See also:* [Types — §11.4](../basic/types.md#114-dynamic-indirection-downcast-classinterface) · [Classes — §14](classes.md#14-rtti-and-dynamic-downcast)

---

## Cross-library inheritance

Inheritance from types defined in an imported library works identically to
inheritance within the same module, provided the `.kdi` description file
is available.  The compiler reads the exported layout, vtable slots, and
base-class offsets from the KDI and generates correct derived code without
access to the original source.

### Rules

The same cross-type restrictions apply as for local inheritance:

| Local type | Imported base | Allowed? |
|---|---|---|
| `struct` | imported `struct` | ✓ |
| `struct` | imported `class` | ✗ error 30035 |
| `struct` | imported `interface` | ✗ error 30035 |
| `class` | imported `class` | ✓ |
| `class` | imported `interface` | ✓ |
| `class` | imported `struct` | ✗ error 30035 |
| `interface` | imported `interface` | ✓ |
| `interface` | imported `class` | ✗ error |
| `interface` | imported `struct` | ✗ error |

### Struct inheriting from an imported struct

```k
module local;
import geom;

struct Point3D : public geom::Point {   // geom::Point has x, y
    z : int;
    Point3D(a: int, b: int, c: int) : geom::Point(a, b), z(c) {}
    sum3() : int { return this.x + this.y + this.z; }
}
```

### Class implementing an imported interface

```k
module local;
import shapes;

class Ellipse : public shapes::IShape {
    a : int;  b : int;
    Ellipse(av: int, bv: int) : a(av), b(bv) {}
    area()      : int { return a * b; }     // implements shapes::IShape
    perimeter() : int { return a + b; }
    sides()     : int { return 0; }
}
```

### Class extending an imported class

```k
module local;
import animals;

class GuideDog : public animals::Dog {
    handler : int;
    GuideDog(v: int, h: int) : animals::Dog(v), handler(h) {}
    speak() : int { return handler * 10; }  // override virtual
    guide() : int { return handler; }
}
```

### Private member obfuscation

When a base class has `private` members, those members appear in the KDI as
*opaque blocks* (size only, no names or types).  The derived class is laid out
with the correct total byte offset — it simply cannot name or access the
private fields.  This is sufficient to compile, run, and link correctly.

### Constructor chaining with imported base

An imported constructor is called in the member initializer list exactly as
with a local base:

```k
MyDerived(args…) : imported::Base(base_args…), local_field(val) { … }
```

The imported constructor's mangled name and signature are read from the KDI.

---

*See also:* [Libraries — Export and Import](../basic/libraries.md) ·
[Classes and Virtuality](classes.md) · [Interfaces](interfaces.md) ·
[Structures](structs.md)
