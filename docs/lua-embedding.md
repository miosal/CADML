# Lua embedding

CADML runs Lua 5.4 for shapes that need a formula, a table or a loop over
points: airfoils, gear teeth, cams. For a plain rect, circle or row of
holes the elements are enough. A worked example is in the
[cookbook](cookbook.md#curves-from-lua).

## 1. Scripts in a file

A module, one file per topic, is the usual form:

```lua
-- lobes.lua
local M = {}

-- a disc of radius r with n lobes, m points around
function M.outline(r, depth, n, m)
  local pts = {}
  for i = 0, m - 1 do
    local a = 2 * math.pi * i / m
    local q = r + depth * math.cos(n * a)
    pts[#pts + 1] = { q * math.cos(a), q * math.sin(a) }
  end
  return cadml.path(pts)
end

return M
```

`import "lobes.lua" as lobes` makes it `{lobes.outline(20, 3, 6, 180)}`.
A module that returns nothing exports its global functions instead;
returning anything but a table is an error.

A few lines can stand in the file, in a
`<script lang="lua"><![CDATA[ ... ]]></script>`, and are called without a
prefix. Without `CDATA`, a `<` in the code would begin an element.

**When a call runs.** The compiler runs it, once per set of values, and
writes the result into the `.fcadml`. A call in a param's default runs
before loops are unrolled, so the param can set a count.

**What goes in and out.** Arguments are numbers, by position; as in Lua,
extra ones are dropped and missing ones are `nil`. A result is a finite number, or text for path data.
Nothing, a table, a boolean, `nan` or infinity is an error that names the
function.

**Each module is sealed.** It has its own globals and its own copies of
the libraries, and cannot change what others see. Inline scripts of a
file share their globals and may call the modules the file imports.

## 2. The sandbox

There are `math`, `string`, `table`, and `assert`, `error`, `ipairs`,
`next`, `pairs`, `pcall`, `select`, `rawlen`, `setmetatable`,
`getmetatable`, `tonumber`, `tostring`, `type`, `_G`, `_VERSION`. `print`
and `warn` do nothing.

| Not there | Why |
|---|---|
| `io`, `os`, `package`, `debug`, `coroutine`, `utf8` | No files, clock, process or introspection |
| `load`, `loadstring`, `loadfile`, `dofile`, `require`, `string.dump` | No code loaded at run time |
| `collectgarbage`, `__gc` | Would escape the memory limits |
| Weak tables (`__mode` is ignored) | Collecting them is work that is not counted |
| `rawget`, `rawset`, `rawequal` | Would read params without the compiler knowing |
| `xpcall` (calling it is an error) | Its handler could run after a limit. Use `pcall` |

### 2.1 Limits

One compile, with every file and module it imports, shares one budget:

| Limit | Value |
|---|---|
| Work | 100 000 000 instructions |
| Memory held at once | 64 MiB |
| Memory allocated in total | 1 GiB |

Going over is one error, such as `scripts ran too long`, in every
version, and `pcall` cannot catch it. The limits count work, not time, so
a file passes or fails alike on every machine.

Work done inside a library function counts too, as it happens: one for
each step of a pattern match, each item that a `table` function moves or
compares, each slot that `pairs` passes, and one for every 16 bytes of
text that is read or compared. Ordinary scripts are far from the limit:
trimming texts, or 40 outlines of 4000 points, pass.

The counting is compiled into Lua: `src/cadml/lua/metered_lua.c`
includes Lua's own sources, unchanged. An installed Lua library cannot
stand in for it.

A program that compiles files from strangers should still run the
compiler where it can be stopped: the worst file known takes some
seconds.

### 2.2 The same output on every run

There is no clock, `math.random` starts from a fixed seed, and `pairs`
visits a table in an order that depends only on the script. Builds for
different platforms may differ in the last digits of `math.sin`, `^` and
the like. So that no address can reach the output:

- `tostring` gives `table` or `function` for such a value, `%s` refuses
  it, and `%p` is refused;
- `next` and `pairs` refuse a table with tables or functions as keys.

## 3. The `cadml` table

### 3.1 `cadml.param(name)`

The value of a param of the script's own file:
`cadml.param("hole-r")`. An unknown name is a Lua error. The same param
is also the variable `hole_r`, with `_` for `-`, unless a script uses
that name for something else.

In a function called from a `<def>`, the def's own params are read. A
param whose default calls a script can be read once functions are called,
not while the scripts load.

### 3.2 `cadml.path(points)`

`cadml.path({{0, 0}, {10, 0}, {10, 10}})` returns
`"M 0,0 L 10,0 10,10 Z"`: a closed outline, each coordinate written so
that it reads back as the same number. Give the points
counter-clockwise.

## 4. Errors

A Lua error is reported at the expression that made the call, with the
script and line: ``Lua call `f`: script:3: attempt to ...`` for inline
scripts (counted from the `<script>`), `lobes:3:` for a module.
