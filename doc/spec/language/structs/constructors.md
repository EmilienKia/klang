# Constructors

[← Index](../index.md) · [Structures](structs.md)

A *constructor* is a special member function that initialises a struct instance.

---

## Contents
1. [Instance constructors](#1-instance-constructors)
2. [Member initializer list](#2-member-initializer-list)
2b. [Class vptr initialization timing](#2b-class-vptr-initialization-timing)
3. [Compiler-generated default constructor](#3-compiler-generated-default-constructor)
4. [Constructor invocation syntax](#4-constructor-invocation-syntax)
5. [Constructor overloading](#5-constructor-overloading)
6. [Static constructors (class initializers)](#6-static-constructors-class-initializers)
7. [Defaulted and deleted constructors](#7-defaulted-and-deleted-constructors)
8. [Examples](#8-examples)
9. [Throws clause on constructors](#9-throws-clause-on-constructors)
10. [Class Template Argument Deduction (CTAD)](#10-class-template-argument-deduction-ctad)
---
## 1. Instance constructors
An instance constructor is a member function whose name matches the struct name.  
It has no return type.
### Grammar
```
ConstructorDecl:
    Identifier '(' [ ParameterList ] ')' [ ':' MemberInitList ] BlockStatement
  | Identifier '(' [ ParameterList ] ')' '->' ('default' | 'delete') ';'
MemberInitList:
    MemberInit { ',' MemberInit }
MemberInit:
    Identifier '(' [ ExpressionList ] ')'
```
**Example:**
```k
struct plop {
    a : int = 3;
    plop(c: int) {
        a = c + 1;
    }
}
```
---
## 2. Member initializer list
A constructor may have a member initializer list after `:`, before the body.  
This initializes fields directly, before the body executes.
```k
struct Point {
    x : int;
    y : int;
    Point(px: int, py: int) : x(px), y(py) {
        // body runs after x and y are initialized
    }
}
```
Member initializers use the syntax `fieldName(expression)`.  
Fields not listed are default-initialized (zero or their declared default value).

## 2b. Class vptr initialization timing

For `class` constructors, the compiler initializes the virtual-pointer (`vptr`) for
the current class before executing the user constructor body, and then performs a
post-body vptr/vbptr fixup after base-constructor execution.

This ordering guarantees that virtual calls made inside the constructor body are
safe and dispatch with the expected class semantics.

```k
class Base {
    value : int;
    Base() : value(0) {}
    touch() { value = 1; }
}

class Derived : public Base {
    Derived() { touch(); }      // safe: vptr already initialized for Derived body
    override touch() { value = 42; }
}
```

`struct` constructors are not affected by this rule because `struct` has no
automatic virtual dispatch and no vptr.
---
## 3. Compiler-generated default constructor
If a struct has no explicitly defined instance constructors and no explicitly deleted default constructor (`-> delete`), the compiler generates a default (no-argument) constructor.  
The generated constructor initializes each field to its declared default value (or zero if no default is specified).

If the struct has any user-defined instance constructor, or if the default constructor is explicitly deleted with `-> delete`, **no** compiler-generated default constructor is added.  
In that case, a default-construction expression (`p : plop;`) requires that a user-defined no-argument constructor exists.

**Note:** Static constructors (class initializers, see §6) are **not** counted as instance constructors and do **not** suppress the compiler-generated default constructor.
---
## 4. Constructor invocation syntax
### Variable declaration with constructor
```k
p : plop(5);           // calls plop(int) constructor
pt : Point(10, 20);    // calls Point(int, int) constructor
```
### Default construction
```k
p : plop;              // calls default (no-argument) constructor
```
If the struct has no constructor, the compiler-generated one is called.

### Temporary construction in expressions
The same syntax can be used in expression context (`T(args…)`) to create an anonymous
stack-allocated temporary.  See [Temporary Object Construction](../expressions/temporary-construction.md).
---
## 5. Constructor overloading
Multiple constructors may be defined with different parameter lists.  
The compiler selects the matching constructor based on argument types.
```k
struct plop {
    a : int = 1;
    plop(c: int) {
        a = 3;
    }
    plop(d: double) {
        a = 5;
    }
}
test_int() : int {
    p : plop(2);       // calls plop(int), a = 3
    return p.a;
}
test_double() : int {
    p : plop(2.0d);    // calls plop(double), a = 5
    return p.a;
}
```
---
## 6. Static constructors (class initializers)
A *static constructor* is a static no-argument void function whose name is exactly the struct name.  
It acts as a class-level initialiser, called once at program startup (before `main`), via the global constructor function.
### Grammar
```
StaticConstructorDecl:
    'static' Identifier '(' ')' [ ':' StaticDepList ] BlockStatement
StaticDepList:
    StaticDep { ',' StaticDep }
StaticDep:
    QualifiedIdentifier '(' ')'
```
The optional dependency list (`: A(), gvar()`) declares that the named struct's static constructor or global variable must be initialised before this one.  
The compiler uses this information to produce a topologically sorted initialisation order.
**Example:**
```k
ctor_called : int;
struct Tracker {
    static Tracker() {
        ctor_called = 42;
    }
}
// Tracker's static constructor is called at program init.
// After init, ctor_called == 42.
```
**With dependency declaration:**
```k
struct B {
    static B() : A() {   // B's static ctor runs after A's
        // ...
    }
}
```
**Constraints:**
- A static constructor cannot be called explicitly.
- It must be no-argument and have no return type.
- There may be at most one static constructor per struct.
- A static constructor is **not** an instance constructor: it does not suppress the compiler-generated default constructor (see §3), and it does not participate in overload resolution for object construction.
---
## 7. Defaulted and deleted constructors

A non-static constructor declaration may use the `-> default ;` or `-> delete ;` suffix instead of a body block `{ ... }`.  
This controls whether the compiler generates an implementation automatically or forbids any use of that constructor.

### Syntax
```
Identifier '(' [ ParameterList ] ')' '->' ('default' | 'delete') ';'
```

### `-> default`

Declares that the compiler should provide the implementation for this constructor, exactly as if the constructor were *not* declared by the user (same member-by-member initialisation logic).  
This is useful to explicitly re-enable a constructor when other user-defined constructors would otherwise suppress the implicit generation.

```k
struct Point {
    x : int = 0;
    y : int = 0;

    Point() -> default;            // explicitly defaulted: behaves like the compiler-generated ctor
    Point(x: int, y: int) : x(x), y(y) {}
}
```

### `-> delete`

Declares that the constructor is *deleted* — it exists in the overload set but **cannot be called**.  
Any attempt to construct a value of the struct using this constructor is a compile-time error.

```k
struct NonCopyable {
    val : int = 0;
    NonCopyable() {}
    NonCopyable(other: NonCopyable&) -> delete;  // copy constructor is forbidden
}
```

### Constraints

- `-> default` and `-> delete` are only allowed on **non-static instance constructors**.  
  They are not valid on destructors, static constructors, or free functions.
- They apply to constructors **regardless of their parameter list**: any constructor overload can be defaulted or deleted.
- A `-> default` constructor is treated exactly like a compiler-generated constructor (field defaults are applied, `_compiler_generated` is true).
- A `-> delete` constructor participates in overload resolution but, if selected as the best match, produces a compilation error.
- If **all** constructors matching a given call are deleted, the compiler reports:  
  *"Use of deleted constructor: a constructor matching N argument(s) exists but has been explicitly deleted with '-> delete'"*.
- Copy-initialising a value from an lvalue of its own type (`b : Box(a)`, `Box(a)`) selects only among the
  copy constructors of that type. A converting constructor such as `Box(base : Base&)` is never preferred
  over `Box(other : const Box&)`, even though the base-reference binding has a cheaper conversion weight.
- Eligible member-constructor templates whose substituted signature is a copy constructor participate
  from the first copy, whether or not an earlier explicit construction instantiated them. Ordinary
  overload ranking applies: an exact mutable-reference binding beats a mutable-to-const binding;
  for otherwise equally ranked candidates, a non-template copy is preferred. Only the selected
  template specialization's body is instantiated.
- A selected deleted or inaccessible copy is an error; the compiler must not fall back to a worse
  overload. Equally ranked best candidates are ambiguous.

### Implicit copy constructor

A **struct** that declares no copy constructor still copies correctly when its bases and members
can be copied implicitly:

- If every base and member is trivially copyable, the value is copied bytewise. The generated
  constructor takes `const T&` and is exported as an ordinary copy constructor, so a `const` source
  (including one of an imported type) can be copied.
- If at least one base or member has its own copy constructor (for instance a `k::String` member) and
  none of the others owns or aliases a resource (owner, pointer, link, view, union), the compiler
  synthesizes a *memberwise* copy constructor. It copies the object bytewise, then re-initialises each
  such base or member through its selected copy constructor, including each array element. The
  compiler-generated copy assignment of a struct then destroys the old value and copy-constructs the
  new one. The synthesized constructor is exported as an ordinary copy constructor.
- The compiler synthesizes **one** implicit copy source form: `const T&` if every subobject can be
  copied from a const source, otherwise `T&` if every subobject can be copied from a mutable source.
  Selection is then performed with that source qualification: a mutable-only leaf does not make
  an enclosing value const-copyable. A const member (or const array element) always requires a
  const-source copy, even when the enclosing source is mutable.
- Otherwise (a raw resource member, or no usable member copy constructor) no copy constructor is
  synthesized: copying an lvalue of that type is rejected (`00F06`) until a copy constructor is declared.
- A constructor-call initializer (`a : Box = Box()`) is a prvalue, not an lvalue copy: it is moved into
  the variable and never requires a copy constructor.

A **class** never receives an implicit copy constructor, not even a bytewise one: copying a class
lvalue (initialisation, constructor expression, assignment or by-value argument) is rejected
(`00F06`) unless the class declares a copy constructor. Constructing a class and moving a prvalue
never need one, and a by-value return of a local variable elides the copy when that local is the one
returned by every `return` of the function (NRVO). Returning anything else by value (a global or
static variable, a parameter, a referenced object, a second local) copies it and therefore needs a
copy constructor. A class is copyable through one of:

- a user-written copy constructor, whose body is responsible for the whole copy;
- an explicitly defaulted copy constructor, `Box(other : const Box&) -> default;` (generated); or
- the `@CopyConstructor` annotation (generated).

An unconstrained or constrained member-constructor template alone is not a class copy opt-in, even
after an explicit construction has instantiated a copy-shaped specialization. Once a dedicated copy
declaration or annotation exists, eligible member-constructor templates participate in copy ranking.
A dedicated copy declared inside a class template remains a dedicated declaration in each enclosing
class specialization.

The two generated opt-ins behave like the struct *memberwise* copy above when a base or member has
its own copy constructor (the declared visibility and source qualification are kept); otherwise the
object is copied bytewise. Bytewise generation does not waive access or reference-binding rules:
a mutable source may bind to a `const` reference, but a `const` source must not bind to a mutable
reference. Copying an lvalue through a temporary (`Box(source)`) or into a named return variable
still requires an accessible copy constructor accepting that source.

Explicitly defaulted mutable and const copy overloads are checked independently; their source
qualification is not silently changed. Each generated base/member copy uses ordinary overload
ranking in the generated constructor's lexical context, including visibility and friendship.
Declaration order must not affect the selected subobject copy or the implicit source form.
These rules also apply to generated copies of aggregate-template specializations.

```k
struct MutableLeaf {
    MutableLeaf() {}
    MutableLeaf(other : MutableLeaf&) {}
}
struct Envelope {
    leaf : MutableLeaf;
}
copyMutable(source : Envelope&) {
    copy : Envelope(source);       // OK: implicit Envelope(Envelope&)
}
copyConst(source : const Envelope&) {
    copy : Envelope(source);       // Error: const must not bind to Envelope&
}
```

A struct or union that has a class base, member or alternative without a
copy constructor receives no implicit copy constructor or copy assignment either, and copying it is
rejected the same way.

A memberwise copy that throws part-way destroys the bases and members already copied, in the
reverse of the copy order, and rethrows. Subobjects not copied yet are not destroyed, and the
source is untouched. If one of those destructors throws, the remaining completed subobjects
are destroyed before that exception propagates in place of the pending one.

#### Exception contract of a generated copy

A compiler-generated memberwise copy constructor has the checked-exception contract of the copy
constructors it actually calls: for each base and member copied by its own copy constructor
(array elements included), the exceptions of the constructor selected for that sub-object and
source qualification. Unselected overloads contribute no exceptions. Contracts of nested generated
copies are computed leaf first, duplicates are merged by type, and a sub-object whose copy contract
is unknown makes the whole contract unknown.
The compiler-generated copy assignment, which copy-constructs the new value, has the same contract.
Every site that copies an lvalue through such a constructor (variable initialisation, constructor
expression, `new`, assignment, by-value argument, named return) applies the ordinary call rules
(error `0x1207`), whether or not the copy constructor is used in the defining module; the
inferred constructor contract is exported in the KDI metadata like a declared one.

An explicitly defaulted copy constructor (`-> default`) keeps its declared `throws` clause. A
declared clause must cover every exception of the copies it performs, otherwise the declaration is
rejected with `0x1207`; the compiler never widens or drops it.

**Implementation limitation:** destructor effects during old-target destruction in generated
assignment and cleanup after a failed copy are not yet checked. This is a separate enforcement
gap, not an exemption from checked-call rules.

---
## 8. Examples
### Basic constructor
```k
module demo;
struct plop {
    a : int = 3;
    plop(c: int) {
        a = c + 1;
    }
    add(c: int) : int {
        return a + c;
    }
}
test() : int {
    p : plop(5);
    return p.add(7);   // (5 + 1) + 7 = 13
}
```
### Constructor with member initializer list
```k
struct Rect {
    w : int;
    h : int;
    Rect(width: int, height: int) : w(width), h(height) {}
    area() : int { return w * h; }
}
test() : int {
    r : Rect(4, 5);
    return r.area();  // 20
}
```
### Static constructor
```k
value : int;
struct Config {
    static Config() {
        value = 100;
    }
}
get_value() : int {
    return value;   // 100, set at program init
}
```
---

## 9. Throws clause on constructors

Constructors may declare a `throws` clause, just like regular functions. The
same exception contract rules apply: callers that construct an object (via
local variable declaration, `new`, or temporary construction) must handle or
propagate the constructor's declared exceptions.

### Grammar

```
ConstructorDecl:
    Identifier '(' [ ParameterList ] ')' [ ':' MemberInitList ] [ ThrowsClause ] BlockStatement
  | Identifier '(' [ ParameterList ] ')' [ ThrowsClause ] '->' ('default' | 'delete') ';'

ThrowsClause:
    'throws' TypeSpec { ',' TypeSpec }
```

### Example

```k
class InitError : public Exception {
    public:
    InitError(code: int) : Exception(code) { }
}

class Sensor {
    value : int;
    public:
    Sensor(v: int) throws InitError {
        if (v < 0) {
            throw InitError(v);
        }
        value = v;
    }
}

test() : int {
    result : int = 0;
    try {
        s : Sensor(10);
        result = s.value;
    } catch (e: InitError&) {
        result = e.getCode();
    }
    return result;
}
```

### Rules

- All types in the `throws` clause must derive from `::k::Throwable`.
- The exception contract checker enforces that callers handle or propagate the
  declared exceptions (same rules as for function calls — see
  [Exception Handling §5](../statements/exceptions.md#5-exception-contract-rules)).
- This applies to all forms of construction: local variable, `new`, and
  temporary construction expressions.

---

## 10. Class Template Argument Deduction (CTAD)

When constructing an instance of a template struct or class, explicit template arguments `<...>`
may be omitted. The compiler deduces the template arguments automatically from constructor arguments:

```k
template<typename T, typename U>
struct Pair {
    first  : T;
    second : U;
    Pair(first : T, second : U) : first(first), second(second) {}
}

// Temporary construction
p1 = Pair(10, 20);            // Deduced as Pair<int, int>

// Variable declaration with constructor syntax
p2 : Pair(10, 20);            // Deduced as Pair<int, int>

// Dynamic allocation
p3 : Pair! = new Pair(10, 20);// Deduced as Pair<int, int>!

// Implicit copy guide
p4 : Pair = Pair(p1);         // Deduced as Pair<int, int>
```

### Positive and Negative Rules

- **Positive:** Argument deduction matches explicit constructor parameters, default arguments, and synthesized copy guides.
- **Negative:** If constructor arguments cannot deduce all un-defaulted template parameters or conflict, compilation fails with `ERR_CTAD_NO_MATCH` (0x1009).
- **Negative:** If multiple constructor overloads deduce conflicting specializations with equal conversion score, compilation fails with `ERR_CTAD_AMBIGUOUS` (0x100A).

---
*See also:* [Structures](structs.md) · [Destructors](destructors.md) · [Function Overloading](../functions/overloading.md) · [Exception Handling](../statements/exceptions.md) · [Templates](../templates/templates.md)
