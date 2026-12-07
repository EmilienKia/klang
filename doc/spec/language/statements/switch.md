# Switch Statement

[← Index](../index.md) · [Statements](statements.md)

## Syntax

```text
SwitchStatement:
    'switch' '(' Expression ')' Statement
    | 'switch' '(' CondVarDecl { ';' CondVarDecl } ';' Expression ')' Statement
    | 'switch' '(' CondVarDecl { ';' CondVarDecl } ')' Statement
CaseStatement:
    'case' CaseLabel ':' Statement
    | 'case' Identifier ':' TypeSpec ':' Statement
CaseLabel:
    TypeSpec
    | ConstantExpression
DefaultStatement:
    'default' ':' Statement
```

## Semantics

The selector is evaluated exactly once. For value labels it must have an
integral or supported enum type, and value labels must be integral compile-time
constants convertible to the promoted selector type. The selector may also be
matched against type labels (see below). Converted case values must be distinct. A switch
may contain at most one `default`.

Control transfers to the first matching `case` in source order, or to `default` when no case matches.
If neither exists, execution continues after the switch. Statements following
the selected label execute normally, including through later labels, until a
control transfer occurs or the switch body ends. A `break` exits the innermost
enclosing loop or switch; `continue` targets the innermost enclosing loop.

### Condition variables

The header may begin with one or more variable declarations, written exactly
like `if` condition variables (`name : Type = expr`, `name : Type(args)`,
`name : Type{...}`; see [If](if.md)). Items are separated by `;`; a trailing
empty item (`switch (a : int = 1; )`) is an error. A header without declarations
is unchanged and keeps all rules in this page.

- Declarations are initialised once, left to right, before the selector is
  evaluated. Later initialisers and the selector may refer to earlier variables.
- The last item is either an expression selector, or a declaration. With no
  selector, the switch dispatches on the final variable, by reference (an owner
  is observed and never moved or copied).
- Initialisation follows standard local-variable rules, not `if` condition
  variable soft-failure: a failing initialiser is not a "no match". A null
  value is dispatched normally and can be matched by `case null:`.
- Scope: the variables are visible in the rest of the header and in the whole
  switch body, including every `case` and `default`, and are not visible after
  the switch. Labels remain scope-free, and their normal matching rules apply.
- Destruction: variables are destroyed in reverse declaration order on normal
  completion, `break`, `continue`, `return` and exceptions. If an initialiser
  throws, only the already completed variables are destroyed. A temporary owner
  created for the selector expression is destroyed first, before the
  condition variables.

```k
switch (a : int = f(); b : int = a + 1; b % 3) {
    case 0: return a;
    case 1: return b;
    default: return 0;
}

switch (p : Base* = find()) {   // dispatches on p
    case null:     return 0;
    case Derived*: return 1;
    default:       return 2;
}
// 'a', 'b' and 'p' are not visible here
```

### Null label

`case null:` is a value label for a selector of pointer (`T*`) or view (`T?`)
type. It matches when the selector is actually null and takes part in
source-order matching like any other label. At most one `null` label may appear
in a switch; a duplicate is an error. `null` is the only non-integral value
label: any other non-integral value label is an error. A `null` label with any
other selector type (including a link `T+`, a reference or an owner) is an
error.

### Type labels

A case label may be a type instead of a constant value. A switch may mix type
labels, `null` and integral value labels. A type label tests whether the
selector can be viewed as that type without any conversion or construction:
no object is created, copied, moved or converted, and no binding variable is
introduced.

Any selector type can be tested against type labels (class, struct and
interface values and indirections, owners, unions, arrays, callables and
primitives); a value label additionally requires an integral or enum selector
(a value label other than `null` with a class selector is an error).

- `case T:` is equivalent to `case T&:`. The other addressers must be written
  explicitly: `case T*:`, `case T?:`, `case T+:`, and `case T#:` / `case T!:`
  for drains and owners.
- A label matches only if the selector could be cast to the label type by the
  normal cast rules, and the cast does not adjust, convert or move anything:
  - identical types match; a class/struct selector also matches its base types
    (static upcast), and a base-typed selector matches a derived or interface
    label by a runtime check of the dynamic type, when both types have RTTI
    (so a derived label cannot match a struct *value* selector, whose dynamic
    type is its static type);
  - unrelated types, different primitive types (no numeric conversion), and
    unions, arrays and owners other than the selector's own type match only
    on identical type (for example `int[3]` matches `int[3]` but not `int[4]`
    or `long[3]`);
  - callable labels match when the normal callable conversion applies without
    adjustment (for example a `(Base+):int` callable matches a
    `(Derived+):int` label, but not the reverse, and `(int):int` does not match
    `(int):long`);
  - a drain selector matches a drain, reference or same-type observer label
    (and a struct upcast through a reference or drain), never a downcast; a
    non-drain selector never matches a drain label;
  - a label that the selector cannot be cast to is simply not a match.
- Owner selectors (`T!`) are observed through their slot and are never moved:
  an owner label matches only the identical owner type; a different owner
  type never matches, and observer labels (`T*`, `T?`, `T+`, `T&`) test the
  owned object. A temporary owner selector (for example the result of a call)
  is held in a hidden owner until the end of the switch and is destroyed
  exactly once on every exit path, including `break`, `return`, `continue` and
  exceptions; it is destroyed before the statement following the switch.
- Nullability: a nullable selector (`T*`, `T?`, a null owner) holding a
  non-null value can match a non-null label (`T&`, `T+`) when cast-compatible.
  A null value never matches a non-nullable label (`T&`, `T+`, `T!`), but does
  match the first nullable label (`T*`, `T?`) it is cast-compatible with, or
  a `null` label, in source order.
- `const`: a `const` selector matches only labels that keep `const`
  (`case const T*:`); a non-`const` selector matches both. A label that would
  drop `const` never matches, even when the types are otherwise compatible.

Labels are tested in source order and the first matching label, type or value,
is selected. `default` is selected only when no label matches, wherever it is
written. The selector is evaluated exactly once, and the fallthrough, `break`
and scope rules below apply unchanged to type labels.

```k
class Base { public Base() {} public dummy() : int { return 0; } }
class Derived : public Base { public Derived() : Base() {} }

describe(p : Base*) : int {
    switch (p) {
        case null:         return 1;   // actual null selector
        case const Derived*: return 2; // runtime type check, const kept
        case Base:         return 3;   // same as 'case Base&:'
        default:           return 0;
    }
}
```

```k
kind(x : int) : int {
    switch (x) {
        case long: return 1;   // never matches: no numeric conversion
        case 5:    return 5;   // value label
        case int:  return 4;   // identical type
    }
    return 0;
}
```

### Type-case bindings

A type label may declare a binding: `case name : TypeSpec : statement`. As for
a plain type label, a bare `T` is equivalent to `T&`, and the other addressers
must be explicit. A plain `case Name:` keeps its meaning. In the binding form,
the first `:` follows the name and the closing `:` is the one that follows the
complete `TypeSpec`, however many `:` that type contains (for example an
addressed callable type such as `*(int):int`, as in `case f : *(int):int : statement`). The
form is recognised by that delimiter after the full type.

- Matching is exactly that of the corresponding plain type label (identity,
  static upcast, RTTI check, nullability and `const` rules). The binding is
  introduced only when the label matches.
- Initialisation: the selector is evaluated once (before dispatch) and the
  binding is initialised from that value. A selector that designates an
  existing object (a variable, a reference, an indirection target or an owned
  object) is aliased: the binding refers to that object, which is not copied
  or moved. A value selector that is not an lvalue (an rvalue) is first
  materialised in a hidden temporary that lives until the switch ends, and the
  binding aliases that temporary. For a non-indirect label type (a value type
  such as `int` or a class), the binding is a reference to the object, so
  assigning to it modifies the selected object. When the conversion needs an adjustment (downcast or interface
  label), the pointer adjusted by the RTTI check is reused, not recomputed.
- Ownership: a binding never takes ownership. A binding whose type would
  transfer ownership (for example a `T!` binding of an owner selector) is
  rejected at compile time; so is a drain binding, and a pointer, link, view
  or reference to an owner or drain type. Reference and observer bindings (`T&`, `T*`, `T?`,
  `T+`) are allowed when the label is compatible; an owner selector stays in
  its slot, is never moved, and is observed through such a binding.
- Scope: `name` is visible in the statement of its own case and in all the
  sibling statements of the switch body that follow it, up to the next switch
  label. It is not visible after that next label (including `default`), nor
  after the switch.
- Lifetime: the binding lives from its initialisation until the next label is
  reached or the switch is exited by any path (`break`, `continue`, `return`,
  exception, normal end).
- Snapshot: the binding is initialised from the selector value evaluated once at
  switch entry. It does not depend on the selector's later changes, nor on a
  mutable user binding that the switch variable names (condition variable
  assignments inside the body do not retarget it).
- Placement: a binding label may be nested in blocks, `if`, loops and `try`
  statements of the switch body, but not inside an expression. Its scope is
  then the statements of the enclosing block that follow it, up to the next
  statement that carries a label of the switch. The statement of a binding
  label itself may contain another label of the switch only when the binding
  is static (see below): the binding is then rebuilt from the selector when
  that inner label is jumped to. For a dynamically tested binding (runtime
  check, or nullable selector into a non-null label) this is an error, because
  the binding would not be defined when the inner label is entered by dispatch.
- Fallthrough: a binding label may be reached by control flow from the
  preceding statements (not only by dispatch). A label whose conversion from
  the selector is static (identical type or upcast, `const` kept, and not a
  nullable selector into a non-nullable label) is rebuilt from the selector on
  every entry path, so it accepts any predecessor, including `default`, code
  without a preceding label, or a loop or `try` body entered from outside.
  The restrictions below apply only to the other (dynamic or nullability-
  narrowing) bindings: for these, fallthrough is accepted only when the
  compiler proves that the conversion cannot fail at runtime on that path.
  The check is deliberately conservative: it accepts only the following, and
  a program that is safe in some other way is still rejected.
  - The flow comes from the immediately preceding label of the same sequence
    (including consecutive labels such as `case null: case b : T*:`), and that
    label either was entered only by dispatch, has a static conversion, or
    itself received a proven fallthrough.
  - The conversion from the preceding label's type to this label's type is
    static: identical type or upcast, `const` kept, and not a nullable type
    into a non-nullable one. A preceding `case null:` proves only a nullable
    target (`T*`, `T?`).
  - A conversion that would need a runtime check (for example base to derived)
    is never proven. For such a non-static binding, fallthrough from `default`, from code with no preceding
    label of this sequence, into a loop or `try`/`catch`/`finally` body from
    outside of it, or after a nested label container, is unprovable and
    rejected, as is any case where incoming paths are ambiguous.
  Entry by dispatch always satisfies the label's matching rules and is
  unaffected. End the preceding statements with `break`, `return`, `throw` or
  `continue` to avoid fallthrough.

```k
describe(p : Base*) : int {
    switch (p) {
        case null:               return 0;
        case d : Derived*:       return d->value();  // 'd' only here
        case b : Base:           return b.dummy();   // Base&
        default:                 return -1;
    }
}
```

```k
bad(p : Base*) : int {
    switch (p) {
        case null: { }                   // may fall through...
        case b : Base: return b.dummy(); // error: reached by fallthrough from a
                                         // path where the selector may be null,
                                         // so the conversion to Base& is unproven
    }
    return 0;
}
```

Accepted fallthrough: a null label proves a nullable target, and a derived
label proves its base:

```k
ok(p : Base*) : int {
    switch (p) {
        case null:
        case b : Base*: return b == null ? 0 : 1;   // null proves T*
    }
    return 0;
}

chain(p : Base*) : int {
    r : int = 0;
    switch (p) {
        case d : Derived*: r += d->foo();           // falls into its base
        case b : Base*:    r += b->foo(); break;
    }
    return r;
}
```

The reverse is rejected (a base label does not prove a derived one):

```k
reverse(p : Base*) : int {
    n : int = 0;
    switch (p) {
        case b : Base*:    n = 1;
        case d : Derived*: return 1;   // error: unsafe fallthrough
    }
    return n;
}
```

Separate, unrelated errors:

```k
scope(p : Base*) : int {
    switch (p) {
        case d : Derived*: return 1;
        default: return d->value();      // error: 'd' is not visible here
    }
}

owner(o : Base!) : int {
    switch (o) {
        case t : Base!: return 1;        // error: binding would transfer ownership
        default: return 0;
    }
}
```

Name resolution: a name in a case label can syntactically be either a value
or a type (for example `case Name:`). It is resolved as follows:

1. If it resolves to a value (a variable or an enum entry), the label is
   a value label, and must then be a valid constant for the selector.
2. Otherwise, if it resolves to a type, the label is a type label.
3. If it resolves to neither, the label is an error: an unresolved identifier
   for a bare name, or an unresolved type for a label with an addresser or
   other type syntax (for example `case Missing*:`).

The form `case a : T : statement` is syntactically ambiguous with the label
`case a:` followed by a statement that starts with a type (for
example a declaration). The
legacy label reading is preferred when `a` resolves to a compile-time constant
(for example an enum entry or a `const` initialised with a constant expression)
or to a type. Otherwise the form is a type-case binding named `a`, which
shadows any visible non-constant variable, parameter or field of the same name.

Labels belong to their nearest enclosing switch and do not create scopes.
Entering a scope past a declaration whose initialization would be bypassed is
an error. Locals in scopes exited by a control transfer are destroyed in reverse
declaration order. Associated `finally` blocks run when their scopes are exited.

```k
classify(value : int) : int {
    result : int = 0;
    switch (value) {
        case 0:
            result = 10;
            break;
        case 1:
        case 2:
            result = 20;
            break;
        default:
            result = 30;
    }
    return result;
}
```

```k
bad(value : int, dynamicValue : int) {
    switch (value) {
        case dynamicValue: { } // error: not a compile-time constant
        case 1: { }
        case 1 + 0: { }        // error: duplicate case value
    }
}
```
