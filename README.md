<p align="center">
  <img src=".github/icon.svg" width="120" alt="CADML" />
</p>

<h1 align="center">CADML</h1>

CADML (CAD Markup Language) is a declarative XML-based language for
parametric solid modelling. This repository contains the language
specification and a C++ reference implementation.

## Status

CADML is experimental. The current version of the language is 0.4;
[`CHANGELOG.md`](CHANGELOG.md) says what each
[release](https://github.com/miosal/CADML/releases) changed. The
language may change without backward-compatibility guarantees. The
implementation has not had a security audit and may contain memory-safety
bugs, so run files from strangers where the process can be stopped and
can do no harm. Do not use it for anything you cannot afford to break or
re-author.

## Repository layout

```
docs/               Language specification and implementation documentation
examples/           Sample .cadml projects
src/cadml/          Parser, types, expressions, Lua runtime
src/cadml_compile/  Bundler (lowers .cadml to .fcadml)
src/engine/         Flat evaluator, exporters, analysis
src/cli/            Command-line binaries
src/wasm/           WebAssembly bindings
tests/              Cross-cutting test suites
web/                Next.js homepage (independent project)
```

## Build

Requires CMake 3.24+ and a C++20 compiler. All third-party
dependencies are fetched and built from source via CMake's
FetchContent; no system install is required.

```bash
cmake --preset default
cmake --build --preset default
ctest --preset default
```

Binaries land under `build/<OS>/bin/`. Example:

```bash
./build/Linux/bin/cadmlstl examples/hex-bolt/hex-bolt.cadml -o hex-bolt.stl
```

The WebAssembly build requires the Emscripten SDK on `PATH`:

```bash
cmake --preset wasm
cmake --build --preset wasm
```

Outputs are `build/wasm/cadml.js` and `cadml.wasm`.

## CLI tools

`src/cli/` produces 14 binaries: `cadmlc`, `cadmlbuild`, `cadmlcheck`,
`cadmlstl`, `cadml3mf`, `cadmlmass`, `cadmlbounds`, `cadmltopo`,
`cadmldiff`, `cadmlmeasure`, `cadmlholes`, `cadmlwalls`, `cadmlsection`,
`cadmllsp`. Each accepts `--help`.
[Check a part](docs/check-a-part.md) says which tool answers which
question.

## Web app

The `web/` directory is an independent Next.js project hosting the
project homepage and running the WASM build in-browser. See
[`web/README.md`](web/README.md) for build instructions.

## Documentation

- [Writing CADML](docs/writing-cadml.md): one page with every element,
  the rules that go wrong most often, and how to check a part. Start
  here, and hand this page to an AI agent that writes CADML.
- [Cookbook](docs/cookbook.md): worked patterns.
- [Check a part](docs/check-a-part.md): which tool answers which
  question.
- [Specification](docs/spec/language.md), normative, with companion
  pages for expressions, path data, and coordinates and units.
- [Upgrading to 0.4](docs/upgrading-to-0.4.md) for files written for 0.3.
- For work on the implementation:
  [architecture](docs/architecture.md), [compiler](docs/compiler.md),
  [evaluator](docs/evaluator.md), [exporters](docs/exporters.md),
  [Lua embedding](docs/lua-embedding.md),
  [error model](docs/error-model.md).

## License

[Apache License 2.0](LICENSE). Third-party attributions in
[`NOTICE`](NOTICE).
