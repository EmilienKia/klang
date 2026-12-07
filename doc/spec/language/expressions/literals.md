# Literals

[← Index](../index.md) · [Expressions](expressions.md)

A *literal* is the source-code representation of a fixed value.

---

## Contents

1. [Integer literals](#1-integer-literals)
2. [Floating-point literals](#2-floating-point-literals)
3. [Boolean literals](#3-boolean-literals)
4. [Character literals](#4-character-literals)
5. [String literals](#5-string-literals)
6. [Null literal](#6-null-literal)

---

## 1. Integer literals

Integer literals represent integer constant values.
They may be written in decimal, hexadecimal, octal, or binary notation.

### Grammar

```
IntegerLiteral:
    DecimalLiteral [ IntegerSuffix ]
    | HexLiteral [ IntegerSuffix ]
    | OctalLiteral [ IntegerSuffix ]
    | BinaryLiteral [ IntegerSuffix ]

DecimalLiteral:
    NonZeroDigit { Digit }
    | '0'

HexLiteral:
    '0x' HexDigit { HexDigit }
    | '0X' HexDigit { HexDigit }

OctalLiteral:
    '0' OctalDigit { OctalDigit }

BinaryLiteral:
    '0b' BinaryDigit { BinaryDigit }
    | '0B' BinaryDigit { BinaryDigit }

IntegerSuffix:
    'i'                  -- int (32-bit), explicit form of the default
    | 'u' | 'ui'         -- unsigned int (32-bit)
    | 'l' | 'l64'        -- signed long (64-bit)
    | 'ul' | 'ul64'      -- unsigned long (64-bit)
    | 'll' | 'l128'     -- signed long long (128-bit)
    | 'ull' | 'ul128'   -- unsigned long long (128-bit)
    | 's'               -- signed short (16-bit)
    | 'us'              -- unsigned short (16-bit)
    | 'b'               -- signed byte (8-bit)
    | 'ub'              -- unsigned byte (8-bit)
```

The default type of an unsuffixed integer literal is `int` (32-bit signed).

### Range

The magnitude of an integer literal is validated exactly against the range of its
type (size and signedness), whatever its base. A literal is never widened
automatically: `2147483648` is an error, while `2147483648L` or `2147483648u` is
valid. A literal that does not fit its type, has no digits, or contains a character
that is not a digit of its base is a compile-time error reported at the literal, in
every context (expressions, constant evaluation, template value arguments, enum
entry values, array sizes, KDI export).

The magnitude of the minimum signed value is accepted only when the literal is the
direct operand of unary `-`, so `-2147483648`, `-128b` and `-9223372036854775808L`
are valid whereas `2147483648`, `1 - 2147483648` and `-2147483649` are not. Unsigned
literals accept `0` through the maximum of their width (`0xFFFFFFFFu`).

| Type | Range |
|------|-------|
| `byte` / `unsigned byte` | -128 … 127 / 0 … 255 |
| `short` / `unsigned short` | -32768 … 32767 / 0 … 65535 |
| `int` / `unsigned int` | -2³¹ … 2³¹-1 / 0 … 2³²-1 |
| `long` / `unsigned long` | -2⁶³ … 2⁶³-1 / 0 … 2⁶⁴-1 |
| `long long` / `unsigned long long` | -2¹²⁷ … 2¹²⁷-1 / 0 … 2¹²⁸-1 |

Compile-time integer constants support the full 128 bits: `long long` literals,
arithmetic, shifts (`1LL << 100`) and comparisons preserve the value at that width.
Casts follow the destination type's conversion rules. Constants of `long long` type
can be used as template value arguments and in
`switch` case labels. Arithmetic wraps modulo 2¹²⁸ (two's complement); division or
modulo by zero, `MIN / -1` and a shift count outside `0 … 127` are not constant
expressions.

### Type of integer literals

| Suffix | Type |
|--------|------|
| (none), `i` | `int` |
| `u`, `ui` | `unsigned int` |
| `s` | `short` |
| `us` | `unsigned short` |
| `l`, `l64` | `long` |
| `ul`, `ul64` | `unsigned long` |
| `ll`/`l128` | `long long` |
| `ull`/`ul128` | `unsigned long long` |
| `b`    | `byte` |
| `ub`   | `unsigned byte` |

The `i` suffix is valid on every integer base (decimal, `0x`, `0o`/`0`, `0b`) and
has the same type as an unsuffixed literal.

The spellings `bi` and `ubi` lex as big-integer suffixes, but no type is assigned to
them yet: they are not supported primitive literal suffixes. Because `bi` is read
greedily, `5bi` is never `5b` followed by the identifier `i`.

Suffix letters are case-insensitive (`UL`, `uLL`, `Ui`, …), and the unsigned marker
`u` always comes first: `ul`, `ull`, `ul128`, `ui`, `us` and `ub` are suffixes,
whereas the reversed `lu` and `llu` are not. The lexer reads `1lu` as the `long`
literal `1l` followed by the identifier `u`, which is a syntax error in a literal
context (e.g. `return 1lu;`). A separate identifier named `lu` or `llu` remains valid
(`1l + lu`).

Letter ambiguities are resolved as follows:

- In a hexadecimal literal, `b` is a hex digit, so `0x5b` is the `int` 91, not a byte
  literal. A byte suffix can still follow hex digits (`0x5ub` is the unsigned byte 5).
- A leading `0b` always starts a binary literal, so `0b` alone is not a zero byte.
  Write a binary digit before the suffix, e.g. `0b0b` for a zero byte.

### Examples

```k
42          // int decimal
0xFF        // int hexadecimal (255)
0b1010      // int binary (10)
0777        // int octal (511)
100u        // unsigned int
10s         // short
64l         // long
255ul       // unsigned long
```

---

## 2. Floating-point literals

Floating-point literals represent IEEE 754 values.

### Grammar

```
FloatLiteral:
    FloatContent [ FloatSuffix ]

FloatContent:
    Digit { Digit } '.' { Digit } [ Exponent ]
    | '.' Digit { Digit } [ Exponent ]
    | Digit { Digit } Exponent

Exponent:
    ( 'e' | 'E' ) [ '+' | '-' ] Digit { Digit }

FloatSuffix:
    'f'   -- float (32-bit)
    | 'd' -- double (64-bit)
```

The default type of an unsuffixed floating-point literal is `float` (32-bit).
Use the `d` suffix for a `double` (64-bit) literal.

### Examples

```k
3.14          // float
3.14d         // double
1.0e10        // float, scientific notation
1.0e10d       // double, scientific notation
.5            // float (0.5)
2.0d          // double literal (important: int 2 would not match a double parameter without this)
```

---

## 3. Boolean literals

### Grammar

```
BooleanLiteral:
    'true'
    | 'false'
```

`true` and `false` are the two values of type `bool`.

### Examples

```k
flag : bool = true;
done : bool = false;
```

---

## 4. Character literals

A character literal represents a single Unicode scalar value. An unprefixed
literal has type `char` (32-bit unsigned, UTF-32), including ASCII literals.
Valid scalar values are U+0000–U+D7FF and U+E000–U+10FFFF; surrogate code
points are not scalar values.

The compiler must decode the complete UTF-8 source character or escape sequence,
not use its first source byte. Thus `'é'` and `'\u00E9'` both have value
0xE9, while `'😀'` and `'\U0001F600'` both have value 0x1F600.
An unprefixed character literal compiles to an LLVM `i32` constant.

### Grammar

```
CharacterLiteral:
    [ EncodingPrefix ] "'" CharacterValue "'"

CharacterValue:
    UnicodeScalar but not "'" or '\'
    | EscapeSequence

EncodingPrefix:
    'u8' | 'u' | 'u16' | 'U' | 'u32'
```

The prefix must be immediately adjacent to the opening quote.

### Escape sequences

| Sequence | Character | Value |
|----------|-----------|-------|
| `\n`     | newline (LF)             | 0x0A |
| `\r`     | carriage return (CR)     | 0x0D |
| `\t`     | horizontal tab (HT)      | 0x09 |
| `\a`     | alert                   | 0x07 |
| `\b`     | backspace               | 0x08 |
| `\f`     | form feed               | 0x0C |
| `\v`     | vertical tab            | 0x0B |
| `\\`     | backslash                | 0x5C |
| `\'`     | single quote             | 0x27 |
| `\"`     | double quote             | 0x22 |
| `\?`     | question mark           | 0x3F |
| `\0`     | null character           | 0x00 |
| `\xNN`   | hexadecimal scalar (one or more hex digits) | (value) |
| `\NNN`   | octal scalar (1–3 octal digits) | (value) |
| `\uNNNN` | Unicode scalar (4 hex digits) | (value) |
| `\UNNNNNNNN` | Unicode scalar (8 hex digits) | (value) |

### Type

| Prefix | Type | Allowed scalar values |
|--------|------|-----------------------|
| (none) | `char` | Any Unicode scalar |
| `u8` | `unsigned byte` | U+0000–U+007F (one UTF-8 code unit) |
| `u` / `u16` | `unsigned short` | U+0000–U+FFFF, excluding surrogates (one UTF-16 code unit) |
| `U` / `u32` | `char` | Any Unicode scalar |

A prefixed character literal must fit in a single code unit of its encoding.
`char` is distinct from the 8-bit `byte` and `unsigned byte` types; an ASCII
character literal does not become a byte merely because its value fits in 8 bits.

### Examples

```k
c   : char = 'A';           // 65
nul : char = '\0';          // null terminator
tab : char = '\t';          // horizontal tab (9)
accent : char = 'é';        // U+00E9, not the first UTF-8 byte 0xC3
emoji  : char = '😀';       // U+1F600
ascii  : unsigned byte = u8'A'; // one UTF-8 code unit

// Comparison with a literal
if (c == 'Z') { ... }

// Appending to a StringBuilder
sb : k::StringBuilder = "Hello";
sb.append_char('!');        // "Hello!"

// Filling a buffer manually
buf : char[]! = new char[4u];
buf[0] = 'H';
buf[1] = 'i';
buf[2] = '\0';
```

---

## 5. String literals

A string literal is a sequence of ASCII characters enclosed in double quotes.
It produces a **static, pre-initialized, read-only** character array that is
allocated once at program load time and shared across uses of the same literal
in the same compilation unit.

> **Current limitation:** String literals are treated as raw ASCII byte
> sequences; escape-sequence decoding is not yet implemented. Full escape
> processing and Unicode support will be added in a future language revision.

### Grammar

```
StringLiteral:
    '"' { StringCharacter } '"'

StringCharacter:
    AsciiCharacter but not '"' or '\'
    | EscapeSequence
```

### Type

A string literal of *n* characters has type **`const char[N]&`**, where
`N = n + 1` — the extra byte is the implicit null terminator.

```
"hello"  →  const char[6]&   (size == 6: 'h','e','l','l','o','\0')
""       →  const char[1]&   (size == 1: '\0')
```

The `size` field of the underlying array struct equals `N` and therefore
**includes the null terminator**. To get only the text length, use `size - 1`.

The internal LLVM layout is `{ i32 size, [N x i8] data }`, identical to the
layout of every K sized array (`T[N]`).

### Deduplication

Identical string literals within the same compilation unit share a single
global constant. No storage is allocated twice for the same content.

### Implicit null terminator

Every string literal automatically includes a `\0` byte after the last
character. Consumers that interpret the array as a C-style null-terminated
string can therefore rely on this terminator being present.

### Passing to functions

A `const char[N]&` literal widens implicitly to `const char[]` (unsized
reference) wherever a `const char[]` parameter is expected. This is the
standard sized-to-unsized array widening conversion and has zero runtime cost.

```k
display(s: const char[]) { ... }   // parameter: const char[] (unsized)
display("hello");                   // OK — const char[6]& widens to const char[]
```

Non-const `char[]` parameters do **not** accept string literals because
literals are read-only.

### Constructing standard library types

String literals integrate directly with `k::String` and `k::StringBuilder`
through constructors that accept `const char[]`:

```k
// Variable initialisation with '= expr' syntax (implicit best-constructor match)
s  : k::String = "hello";
sb : k::StringBuilder = "world";

// Explicit constructor call syntax
s2 : k::String("hello world");

// As a function argument
greet(name: const k::String&) { ... }
greet(k::String("Alice"));

// Appending a literal to a builder
builder : k::StringBuilder;
builder.append("Hello").append(", ").append("world");
```

The constructors copy the literal content into a new heap-allocated buffer;
the static global literal is never modified.

### Examples

```k
// Reading the size (includes null terminator)
read_size(s: const char[]) : unsigned int { return s.size; }
read_size("hi");    // returns 3

// Subscript access
first(s: const char[]) : char { return s[0]; }
first("ABC");       // returns 'A'

// Building a String from a literal
name : k::String = "Alice";
assert(name.size() == 5u);      // text length, not array size

// Building and extending a StringBuilder
sb : k::StringBuilder("Hello");
sb.append_char(',').append(" world");
result : k::String(sb);         // "Hello, world"
```

---

## 6. Null literal

`null` represents the null pointer value.  It has a dedicated type (`null`) that
is distinct from every other type.  `null` is implicitly convertible to any
nullable indirection type: pointer (`T*`), view (`T?`), and owner (`T!`).

### Grammar

```
NullLiteral:
    'null'
```

### Type rules

| Context | Behaviour |
|---|---|
| Initialise `T*`, `T?`, `T!` | `null` is accepted; stored as a null pointer |
| Assign `T*`, `T!` | `null` is accepted; stored as a null pointer |
| Assign `T?` | **Compile-time error** — view cannot be re-assigned after initialisation |
| Compare with `==` / `!=` against any indirection (`T*`, `T+`, `T?`, `T!`) | Address comparison; result is `bool` |
| Boolean context (`if`, `while`, `&&`, `\|\|`, `!`) | `null` converts to `false` |
| Initialise/assign `T&` or `T+` | **Compile-time error** — references and links are non-null |

### Examples

```k
p : int* = null;
o : Foo! = null;
view : Bar? = null;

if (p == null) { /* ... */ }
```

---

*See also:* [Types](../basic/types.md) · [Expressions](expressions.md)
