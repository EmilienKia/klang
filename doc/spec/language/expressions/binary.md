# Binary Operators

[← Index](../index.md) · [Expressions](expressions.md)

Binary operators combine two operands to produce a value.

> **Operator overloading:** Aggregate operands and array comparisons can use
> matching operator functions. See [Operator Overloading](../functions/operators.md).

---

## Contents
1. [Arithmetic operators](#1-arithmetic-operators)
2. [Bitwise operators](#2-bitwise-operators)
3. [Shift operators](#3-shift-operators)
4. [Comparison operators](#4-comparison-operators)
5. [Logical operators](#5-logical-operators)
6. [Conditional (ternary) operator](#6-conditional-ternary-operator)
---
## 1. Arithmetic operators
All arithmetic operators require operands of numeric (integer or floating-point) type.  
The result type follows the promotion rules below (wider type wins). The other
operand must be converted to the result type before the operation.

- A floating-point type is wider than any integer type; `double` is wider than `float`.
- Between two integer types, or two floating-point types, the larger size is wider.
- Otherwise (same size, e.g. `int` and `unsigned int`), the left operand type is used.
- An enum operand takes part with its underlying type. A `boolean` right operand
  is converted to the left type; a `boolean` left operand is an error.

The same rules apply to the bitwise operators when both operands are integers.
Shift operators always have the left operand type. Compound assignments keep the
type of their target.

```k
f(a : unsigned int, b : unsigned long) : unsigned long { return a + b; } // unsigned long
g(a : int, b : double) : double { return a * b; }                        // double
h(a : byte) : int { return a + 1; }                                      // int
invalid(a : bool) : int { return a + 1; }                                // Error
```
| Operator | Operation | Grammar rule |
|----------|-----------|--------------|
| `+`      | Addition  | `AdditiveExpr '+' MultiplicativeExpr` |
| `-`      | Subtraction | `AdditiveExpr '-' MultiplicativeExpr` |
| `*`      | Multiplication | `MultiplicativeExpr '*' PmExpr` |
| `/`      | Division | `MultiplicativeExpr '/' PmExpr` |
| `%`      | Modulo | `MultiplicativeExpr '%' PmExpr` |
```k
a + b        // addition
a - b        // subtraction
a * b        // multiplication
a / b        // division (integer truncation for integer operands)
a % b        // modulo (remainder)
```
**Notes:**
- Integer division truncates toward zero.
- `%` is only meaningful for integer operands.
- Division by zero is undefined behaviour.
---
## 2. Bitwise operators
Bitwise operators require integer operands. They operate on the binary representation.
| Operator | Operation | Grammar rule |
|----------|-----------|--------------|
| `&`      | Bitwise AND | `BinAndExpr '&' EqualityExpr` |
| `\|`     | Bitwise OR  | `InclusiveBinOrExpr '\|' ExclusiveBinOrExpr` |
| `?`      | Bitwise XOR | `ExclusiveBinOrExpr '?' BinAndExpr` |
```k
a & b        // bitwise AND
a | b        // bitwise OR
a ? b        // bitwise XOR
```
**Examples:**
```k
mask : int = flags & 0xFF;   // keep low 8 bits
combined : int = a | b;      // set union
toggled : int = state ? bit; // toggle bit
```
---
## 3. Shift operators
Shift operators require integer operands.
| Operator | Operation | Grammar rule |
|----------|-----------|--------------|
| `<<`     | Left shift  | `ShiftingExpr '<<' AdditiveExpr` |
| `>>`     | Right shift | `ShiftingExpr '>>' AdditiveExpr` |
```k
a << b       // shift a left by b bits
a >> b       // shift a right by b bits
```
Left shift fills the vacated bits with zeros.  
Right shift is arithmetic (sign-extending) for signed types and logical (zero-filling) for unsigned types.
---
## 4. Comparison operators
Comparison operators compare two values and return a `bool`.
For two unsigned integer primitive operands of different widths, the narrower
operand must be converted to the wider operand's type before comparison. Otherwise,
unless exactly one operand is `bool`, the right operand is converted to the left
operand's type. Enum operands compare as their underlying type, and compile-time
evaluation must follow the same conversions as runtime evaluation.

```k
f(a : unsigned long) : bool { return a > 1.5; }        // 1.5 is converted to unsigned long
g(a : unsigned int) : int { return a <=> 0x100000001ul; } // compared as unsigned long
invalid(a : int*) : bool { return a == 1; }            // Error
```

| Operator | Meaning | Grammar rule |
|----------|---------|--------------|
| `==`     | Equal | `EqualityExpr '==' RelationalExpr` |
| `!=`     | Not equal | `EqualityExpr '!=' RelationalExpr` |
| `<`      | Less than | `RelationalExpr '<' ShiftingExpr` |
| `>`      | Greater than | `RelationalExpr '>' ShiftingExpr` |
| `<=`     | Less than or equal | `RelationalExpr '<=' ShiftingExpr` |
| `>=`     | Greater than or equal | `RelationalExpr '>=' ShiftingExpr` |
```k
a == b       // true if a equals b
a != b       // true if a differs from b
a < b        // true if a is strictly less than b
a > b        // true if a is strictly greater than b
a <= b       // true if a is less than or equal to b
a >= b       // true if a is greater than or equal to b
```

### Array value comparisons

Module `k` provides free comparison templates for arrays with the same element
type. Fixed-size arrays and unsized array references can be compared without
copying. `==` compares lengths first, then elements in increasing index order
using `==`, stopping at the first mismatch. `!=` is `!(left == right)`.
`<=>` compares the common prefix in index order using the element `<=>`;
the first negative or positive result yields `-1` or `1`. If the prefix is
equal, the shorter array is less; equal lengths yield `0`. The relational
operators can be synthesized from this `<=>`.

The element `==` expression must be usable as `bool` for array equality and
inequality. Array ordering requires element `<=>` and a result that can be
compared with zero using `<` and `>`. The standard templates cannot compare
arrays of different element types; without another viable overload such
comparisons, and comparisons whose required element operation is unavailable,
must be rejected.
Element comparisons are evaluated once per visited pair; a length mismatch
performs no element equality comparisons. Indirection comparisons continue to
compare addresses rather than array contents.

```k
test() : bool {
    a : int[2]{1, 2};
    b : int[3]{1, 2, 3};
    return a < b && a != b && (a <=> b) == -1;
}

struct Uncomparable {}
invalid() : bool {
    a : Uncomparable[1]{};
    b : Uncomparable[1]{};
    return a == b;  // Error: element equality is unavailable.
}

invalidTypes() : bool {
    a : int[1]{1};
    b : long[1]{1L};
    return a == b;  // Error: the standard template requires one element type.
}
```

### Sequence comparisons

Module `k` provides a namespace-level template `<=>` for two
`const Sequence<T>&` operands, including operands backed by different concrete
sequence types. It compares corresponding elements once in iterator
traversal order. The first negative or positive element result yields `-1` or
`1`; after an equal prefix, simultaneous exhaustion yields `0` and the sequence
that exhausts first is less. The element `<=>` must be valid and its result
must support comparison to zero with `<` and `>`.

The comparison consumes an iterator from each sequence through the first
mismatch or exhaustion. Detecting exhaustion may consume one extra element of
the longer sequence. Single-use sources are consumed, traversal order is
defined by the sequence (and may be unspecified for unordered collections),
and equivalent infinite or nonproductive sequences may never terminate. The
operator uses no identity, size, or allocation-based shortcut.

Module `k` also provides `<=>` templates for `const T[]&` and
`const Sequence<T>&` in either operand order. The element type must be the same
for both operands. They compare array elements in index order against sequence
elements in iterator order, evaluating the left element's `<=>` with the
right element once per pair. The first nonzero result is normalized to `-1`
or `1`; after an equal prefix, simultaneous exhaustion yields `0` and the
shorter operand is less. The element result must support `< 0` and `> 0`.
No identity, size, allocation-based, or bytewise shortcut is used.

The sequence iterator is consumed through the first mismatch or exhaustion;
detecting an array prefix consumes one additional sequence element. A
single-use source loses the traversed elements, and a nonproductive sequence
may prevent the comparison from terminating even when the array is exhausted.

```k
compare(left : const Sequence<int>&, right : const Sequence<int>&) : int {
    return left <=> right; // Lexicographic iterator-order comparison.
}

compareArray(left : const int[]&, right : const Sequence<int>&) : int {
    return left <=> right;
}

struct UnorderedElement {}
invalidSequence(left : const Sequence<UnorderedElement>&,
                right : const Sequence<UnorderedElement>&) : int {
    return left <=> right; // Error: element <=> is unavailable.
}

invalidMixed(left : const int[]&, right : const Sequence<long>&) : int {
    return left <=> right; // Error: the standard template requires one element type.
}
```

### Address comparison for indirection types

The `==` and `!=` operators can be used to compare the **addresses** held by
indirection types: pointer (`T*`), link (`T+`), view (`T?`), and owner (`T!`).
The `null` literal may appear on either side.

These operators compare the raw pointer addresses, **not** the pointed-to objects.
Two indirections are equal if they point to the same memory address.

```k
x : int = 42;
p1 : int* = &x;
p2 : int* = &x;
p1 == p2     // true — same address
p1 == null   // false — p1 is non-null
null == null  // true
```

| Left type | Right type | Result | Semantics |
|---|---|---|---|
| `T*`, `T+`, `T?`, `T!` | `T*`, `T+`, `T?`, `T!` | `bool` | Address comparison |
| `T*`, `T+`, `T?`, `T!` | `null` | `bool` | Null check |
| `null` | `T*`, `T+`, `T?`, `T!` | `bool` | Null check |
| `null` | `null` | `bool` | Always `true` for `==`, `false` for `!=` |

> **Note:** References (`T&`) are **excluded** from address comparison. When `==`
> or `!=` is applied to references, the comparison is on the **pointed-to values**
> (existing primitive/struct comparison semantics).

> **Note:** Only `==` and `!=` are supported for address comparison. Relational
> operators (`<`, `>`, `<=`, `>=`) on indirections are a compile-time error.

### Comparison operators on aggregate types

When either operand is a user-defined aggregate type (struct, class, or interface),
the operator must be provided by an [operator function](../functions/operators.md).
Rather than requiring all six operators to be declared explicitly, the compiler
applies a fallback rule: if the exact operator is not declared, it tries to
**synthesize** it from another declared comparison operator (e.g. synthesizing
`!=` from a declared `==` via negation, or synthesizing all four relational
operators from a single declared `<`). See
[Operators — §9. Comparison operator fallback (synthesis)](../functions/operators.md#9-comparison-operator-fallback-synthesis)
for the exhaustive derivation table and priority rule.

**Examples:**
```k
min(a: int, b: int) : int {
    if (a < b) return a;
    else return b;
}
eq(a: char, b: char) : bool { return a == b; }
```
---
## 5. Logical operators
Logical operators work on boolean values (or values implicitly convertible to `bool`).
| Operator | Meaning | Grammar rule |
|----------|---------|--------------|
| `&&`     | Logical AND | `LogicalAndExpr '&&' InclusiveBinOrExpr` |
| `\|\|`   | Logical OR  | `LogicalOrExpr '\|\|' LogicalAndExpr` |
```k
a && b       // true only if both a and b are true
a || b       // true if at least one of a or b is true
```
**Short-circuit evaluation (and-then / or-else):**

Built-in `&&` and `||` use **short-circuit evaluation**: the right operand is only evaluated
if its value could change the result.

- `&&` (**and-then**): if the left operand is `false`, the result is `false` without
  evaluating the right operand.
- `||` (**or-else**): if the left operand is `true`, the result is `true` without
  evaluating the right operand.

This makes null-guard patterns safe — the dereference is only reached when the
pointer is known to be non-null:
```k
if (p != null && *p > 0) { ... }   // *p only evaluated if p is non-null
if (p && *p > 0) { ... }           // same, using implicit bool conversion
if (failed || *fallback == 0) { ... }  // *fallback skipped if failed is true
```

### Implicit boolean conversion for indirection types

Indirection types — pointer (`T*`), link (`T+`), view (`T?`), and owner (`T!`) —
are **implicitly convertible to `bool`**. A non-null indirection converts to `true`;
a null indirection converts to `false`.

This implicit conversion applies wherever a `bool` is expected:
- `if` / `while` / `for` conditions
- logical operators `&&`, `||`, `!`
- any expression context requiring `bool`

| Source type | Conversion | Result |
|---|---|---|
| `T*`, `T+`, `T?`, `T!` (non-null) | → `bool` | `true` |
| `T*`, `T+`, `T?`, `T!` (null) | → `bool` | `false` |
| `null` literal | → `bool` | `false` |

> **Note:** A reference (`T&`) is not converted by testing its address.
> Its referred value may still be convertible to `bool`, including through an
> aggregate's conversion operator.

**Examples:**
```k
p : int* = get_ptr();
if (p) {
    // p is non-null — safe to dereference
    val : int = *p;
}
if (!p) {
    // p is null
}
// Combine with logical operators:
if (p && q) { ... }   // both non-null
if (p || q) { ... }   // at least one non-null
```

### Aggregate boolean conversions

If no matching overloaded `operator &&` or `operator ||` is selected, an
aggregate operand may provide `operator() : bool`. The built-in logical
operator must invoke the conversion on the original operand without copying
it. Const operands require a const conversion operator.

The right operand, including its boolean conversion, must be skipped when
short-circuiting. An overloaded logical operator is an ordinary function call
and does not provide the built-in short-circuit guarantee.

```k
struct Flag {
    value : bool;
    Flag(v : bool) : value(v) {}
    const operator() : bool { return value; }
}

enabled : const Flag(true);
if (enabled || performFallback()) { ... } // Fallback is not evaluated.

struct NoBool {}
invalid : NoBool;
result : bool = invalid && true; // Error: NoBool cannot convert to bool.
```
---
## 6. Conditional (ternary) operator
The conditional expression `cond ? then : else` evaluates `cond` and yields
`then` if true, `else` otherwise.

### Grammar
```
ConditionalExpr:
    LogicalOrExpr '?' ConditionalExpr ':' ConditionalExpr
```

### Semantics

1. `cond` is implicitly converted to `bool` (same conversion rules as `if`/`while` conditions).
2. Exactly one branch is evaluated:
   - if `cond` is `true`, only `then` is evaluated;
   - if `cond` is `false`, only `else` is evaluated.
3. The two branches are type-unified:
   - if both branches already have the same type, that type is used;
   - otherwise, implicit conversions are attempted and the best common target is selected;
   - if no common type can be formed, compilation fails.
4. The resulting type can be primitive, enum, union, aggregate, reference, pointer/link/view, or owner, as long as the branch conversions are valid.

For aggregate-by-value results, normal temporary materialization and full-expression
cleanup rules apply (same lifetime rules as other expression temporaries).

```k
max : int = (a > b) ? a : b;
label : char* = (x > 0) ? "positive" : "non-positive";
selected : int& = choose_left ? left : right;
```
---
*See also:* [Unary Operators](unary.md) · [Assignment Operators](assignment.md) · [Expressions](expressions.md) · [Operator Overloading](../functions/operators.md)
