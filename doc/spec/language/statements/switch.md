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

Name resolution: a name in a case label can syntactically be either a value
or a type (for example `case Name:`). It is resolved as follows:

1. If it resolves to a value (a variable or an enum entry), the label is
   a value label, and must then be a valid constant for the selector.
2. Otherwise, if it resolves to a type, the label is a type label.
3. If it resolves to neither, the label is an error: an unresolved identifier
   for a bare name, or an unresolved type for a label with an addresser or
   other type syntax (for example `case Missing*:`).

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
        case dynamicValue: ; // error: not a compile-time constant
        case 1: ;
        case 1 + 0: ;        // error: duplicate case value
    }
}
```
