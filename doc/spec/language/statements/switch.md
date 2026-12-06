# Switch Statement

[← Index](../index.md) · [Statements](statements.md)

## Syntax

```text
SwitchStatement:
    'switch' '(' Expression ')' Statement
CaseStatement:
    'case' ConstantExpression ':' Statement
DefaultStatement:
    'default' ':' Statement
```

## Semantics

The selector is evaluated exactly once and must have an integral or supported
enum type. Case expressions must be integral compile-time constants convertible
to the promoted selector type. Converted case values must be distinct. A switch
may contain at most one `default`.

Control transfers to the matching `case`, or to `default` when no case matches.
If neither exists, execution continues after the switch. Statements following
the selected label execute normally, including through later labels, until a
control transfer occurs or the switch body ends. A `break` exits the innermost
enclosing loop or switch; `continue` targets the innermost enclosing loop.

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
