# Compiler

How a `.cadml` becomes a `.fcadml`, for people who work on
`src/cadml/` and `src/cadml_compile/`. What the output means is in
[language.md](spec/language.md) §9 and §10.

## 1. Parser

`parse()` works in two steps on one text. The frontmatter is read line by
line up to the first `<`. The rest is wrapped in a root element, which is
dropped again, and read with pugixml.

The parser knows one file. It checks elements and attributes against one
table (`parser_checks.hpp`), names against the reserved set of the
version the file declares, and the syntax of expressions. Names it does
not know become instances; whether they exist is for the compiler to say.
It goes on after an error, so that an editor gets as much as possible.

## 2. Passes

`run_lowering` in `bundler.cpp` runs them in this order:

1. **Imports**, depth first, through a source provider: the file system,
   or a list of files in memory. A path that leaves the entry's folder, a
   cycle, or a missing file is an error. A file imported twice is read
   once. `<stl src>` and `texture` are embedded here.
2. **Names** (`namespaces.cpp`). While every file's names are still its
   own, each instance is resolved in the file that wrote it, and defs
   get names that are unique in the document. Later passes and the engine
   need one lookup and no scoping rules. The name as written is kept for
   diagnostics.
3. **Loops, patterns, script calls** (`unrollers.cpp`,
   `lua_string_eval.cpp`, `specialise.cpp`). Copies of a loop body stand
   in a `<group iteration="k">`. Where an instance sets a param that a
   count, a mate or a script call depends on, the def is copied for those
   values and the instance points at the copy; the three steps repeat
   until no new copy is asked for.
4. **Assemblies** (`assembly_compiler.cpp`). Ports are evaluated with the
   params of their part, mates placed from the root outwards, and each
   assembly becomes a part of groups.
5. **Checks and params.** Bounds of params, scaling between units, params
   moved into the body, undefined names, defs that draw themselves,
   selectors.
6. **Output** (`serializer.cpp`).

`<cut>` stays for the engine, because the cutting plane depends on the
size of the solid.

## 3. Lua

Each file has its own Lua state with its scripts and the modules it
imports; the budget is shared by the whole compile. A call runs with the
params of the body it stands in. See [Lua embedding](lua-embedding.md).

## 4. Same input, same output

The output of one build depends only on the bytes of the sources. Maps are not walked
in hash order, scripts have no clock and a fixed random seed, and paths
in the output are relative with forward slashes. Compiling the output
again gives the same bytes; tests hold the examples to both.
