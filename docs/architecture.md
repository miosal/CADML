# Architecture

For people who work on the implementation or embed it. To write a part,
read [Writing CADML](writing-cadml.md).

```
.cadml + imports ─▶ compiler ─▶ .fcadml (Document) ─▶ evaluator ─▶ meshes ─▶ exporters, checks
```

Each stage reads only what the one before returns. The compiled document
needs no source files and no Lua, so it can be built on another machine.

## Stages

| Stage | Call | Returns | Page |
|---|---|---|---|
| Parser | `cadml::parse` | `Document`: settings, params, imports, a node array | [compiler](compiler.md) |
| Compiler | `compile::compile_file`, `compile_string`, `compile_in_memory` | `CompileResult`: the flat `Document` and its text | [compiler](compiler.md) |
| Evaluator | `engine::evaluate_flat` | `FlatEvalResult`: one mesh per part | [evaluator](evaluator.md) |
| Exporters | `write_stl_binary`, `write_3mf`, `export_gltf` | Files | [exporters](exporters.md) |

Every result has `errors`, `warnings` and `ok()`. A result with errors is
not fit for the next stage ([error model](error-model.md)).

## Libraries

| Folder | Holds | Depends on |
|---|---|---|
| `src/cadml/` | Parser, document, expressions, Lua sandbox, vector and mesh types | pugixml, Lua |
| `src/cadml_compile/` | The compiler. It alone reads imports | `cadml` |
| `src/engine/` | Evaluator, exporters, analysis | `cadml`, Manifold, Clipper2 |
| `src/cli/` | One file per command-line tool, and `cadmllsp` | the libraries |
| `src/wasm/` | The JavaScript binding | the libraries |

Libraries never depend on tools. [Check a part](check-a-part.md) lists
the tools; `cadmlc` compiles, `cadmlbuild` compiles and writes only what
passes the checks, and `cadmllsp` is a language server on stdio that
publishes the compiler's findings on every change and the engine's when
a file is opened or saved.

## The document

`Document::nodes` is a flat array. Parents and children are indices, so a
document can be copied and moved. Top-level elements have no parent. A
node holds its type, a struct of attributes for that type (with
expressions as text), its children, and a `SourceRange`: file id, line,
column. A pass that removes a node marks it `dead`.

**A `SourceRange` always points at a line the author wrote.** A pass that
makes a node gives it the range of the element that caused it; a copy
keeps the range of its original.

## Threads

Every stage runs in the thread that calls it and shares nothing with
other calls, so designs may be built side by side. Manifold uses threads
of its own in the native build, none in WebAssembly.
