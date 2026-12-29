# Expressions

The `{…}` expression language of attribute values and `param`
declarations. An expression works out a number from params, arithmetic
and built-in functions. A call to a script function may also return text
(path data). Anything more goes into Lua.

## 1. Where expressions appear

| Context | Example |
|---|---|
| `param` default, with or without braces | `param x = {a * 2 + 1}`, `param x = a * 2 + 1` |
| An attribute that takes one number | `<extrude height="{plate-t + 2*overshoot}">` |
| Path data, a transform, a vector | `d="M {bore-r},0 L {od/2},0 …"`, `translate({x}, 0, {-t})`, `position="0 0 {h}"` |
| A name in a loop | `id="bolt-{i}"`, `at="plate.hole-{i}"` |

Where one number is expected, the value is one number or one `{…}`, with
an optional sign before the braces. A block that touches another block
or a character of a number (`{w}{w}`, `{w}5`) is an error from 0.4, a
warning before.

Path data may hold several blocks: each is replaced by its value. In a
transform or a vector each argument is one number. In `id`, `at` and
`port` a block is put into the name; arithmetic such as `{i - 1}` must
give a whole number.

## 2. Identifiers

Names of params, defs and imports are kebab-case, `[a-z][a-z0-9-]*`. The
name of a script function is a Lua name and may hold `_` and capitals.

A bare name is a param in scope (a `<param>` of the enclosing `<def>`, or
a param of the same file), the variable of an enclosing `<for>`, or the
constant `pi` or `tau`. A name followed by `(` is a function (§7).
Anything else is an error from 0.4: a file sees only its own names
([language.md §9.5](language.md#95-every-file-is-a-namespace)).

**A hyphen directly between letters or digits belongs to the name.**
`{w-2}` and `{w-wall}` are each one name. To subtract, put spaces around
the minus: `{w - 2}`. When the long name is not declared and its first
part is, the error says exactly this.

### 2.1 Params in Lua

A Lua name cannot hold `-`, so a script sees param `hub-r` as the
variable `hub_r`: every `-` becomes `_`. Arguments of a call are passed
as values, so their names do not matter to the function.

## 3. Numbers

`123`, `3.14`, `1.5e-3`, `-7.2`: IEEE 754 doubles with a decimal point,
never a comma, and no unit suffix. `.5`, `5.`, `1E1`, `+5` and `05` are
numbers too, `0x10` and `1_0` are not.

## 4. Text

There are no string literals. Text comes only from a script function and
is put into path data as it is: `<path d="{cw.outline(n)}"/>`. Where a
number is needed, text is an error from 0.4, also text such as `"12"`.

## 5. Arithmetic

From loosest to tightest: `+ -`, then `* / %`, then unary `-` and `+`,
then `( )`. `-x*y` is `(-x)*y`. `5/2` is `2.5`; `%` has the sign of its
left side.

There is no `^` (use `pow(x, y)`) and there are no comparisons (use
`min()`, `max()` or a script function). The error for either says so.

## 6. Vectors

A vector is an attribute of three numbers separated by spaces, each a
literal or an expression: `position="{x} {y} {z}"`. An expression itself
has no vector value.

## 7. Functions

```
function-call  := qualified-name "(" [ expression { "," expression } ] ")"
qualified-name := identifier { "." identifier }
```

An unqualified name is first looked up among the built-ins (§7.1). A
built-in called with the wrong number of arguments is an error. Any other
name is a Lua function: of the file's inline scripts, of an imported
module (`airfoils.naca(2412, chord, 40)`), or of Lua's `math`
(`math.max(a, b, c)`). A script function with the name of a built-in is
reached only from Lua.

Arguments are numbers, by position. As in Lua, a script function drops
those it does not take and sees `nil` for those not given. Only functions are reached this way: `{math.pi}` and `{alias.value}` are
errors.

### 7.1 Built-in functions

| Function | Result |
|---|---|
| `sin(a)`, `cos(a)`, `tan(a)` | of an angle in **degrees** |
| `asin(x)`, `acos(x)`, `atan2(y, x)` | an angle in **degrees** |
| `sqrt(x)`, `abs(x)`, `pow(x, y)` | |
| `min(a, b)`, `max(a, b)` | two arguments; nest them for more |
| `floor(x)`, `ceil(x)`, `round(x)` | towards −∞, towards +∞, to the nearest whole number (a half goes away from zero) |

Lua's `math.sin` and the like take radians: `{sin(30)}` is 0.5 and
`{math.sin(30)}` is −0.988.

The constants `pi` and `tau` (2·pi) are always there. A param of that
name hides them.

## 8. When expressions are worked out

- Without a script call, an expression is copied into the `.fcadml` as
  written, and the engine works it out.
- An expression that calls a script function is worked out by the
  compiler and replaced by its value; a number is written with 17
  significant digits.

Params are evaluated in the order they are declared. A reference to a
param declared further down is an error from 0.4, a warning before. A
default that calls a script is worked out before loops are unrolled;
attributes in the body after that, so they see the loop's value.

## 9. Errors

An expression error has the position of the attribute. Its category is
`schema` from the parser, `vocabulary` (an unknown name) or `lua` from
the compiler, `engine` from the engine.

| Error | Cause |
|---|---|
| Undefined name | It is in no scope of this file |
| Not an expression | `10mm`, `1,5`, `{w}{w}`, two values without an operator, `^`, a comparison, unbalanced parentheses |
| Wrong number of arguments | "`max` takes 2 arguments, not 3" |
| Division or modulo by zero | An error in every version |
| No real value, or too large | `sqrt(-1)`; `1e400`, `pow(10, 400)` |
| A script failed | The message holds Lua's text, with the script and line |
| What a script returned | Nothing, a table, a boolean, `nan` or infinity, or text where a number is needed; the message names the function |
| Nested too deeply | More than 256 brackets, calls or signs inside each other; an error in every version |

The parser checks the syntax of every numeric attribute and param default
without evaluating it, so a mistake is reported even where the value is
never used.
