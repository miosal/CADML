# Changelog

## 0.4.0 (2026-12-29)

Files that declare `version 0.3` or older keep compiling: what 0.4
reports as an error is a warning there.
[Upgrading to 0.4](docs/upgrading-to-0.4.md) lists every warning with
what to write instead, and the mistakes that were corrected for files of
every version.

### Language

- **Geometry that cannot be built as written is an error.** A size of
  zero, an unknown or missing attribute, an expression that cannot be
  read, a modifier on a shape it does not accept, a selector that
  matches nothing, an empty part and an element that stands where it is
  not read each stop the build with one line that names the element and
  says what to write.
- **Every file is a namespace.** A file sees only its own params, defs,
  imports and script functions. Values cross into another file on the
  instance: `<bolt length="{length}"/>`.
- **Paths with holes.** Sub-paths of one `<path>` make holes and
  islands in `<extrude>` and `<revolve>`.
- **One curve accuracy.** Every curve stays within 0.005 mm of the true
  one, whatever the `units`; `segments` sets a count.
- **Params.** A default may call a script and still set a loop count. An
  instance may set a param that a loop, a pattern, a mate or a script
  depends on. `min` and `max` hold for every value a param ends up with.
- **Assemblies.** A mated part is turned as well as moved. `up` on a port
  is optional. A mating instance may stand beside the one it mates to
  (`at="plate.top"`). Loops and placed groups may hold instances.
  Imported assemblies keep their mates. Mates that contradict each other
  and an `up` along the port's normal are errors.
- **Units across files.** A part from a file with other `units` is
  scaled to the importing file's units.
- **Each file by its own version.** An older file imported into a 0.4
  document keeps its warnings.
- **Numbers are read whole.** `10mm`, `2 3` and `{w}{w}` are errors
  wherever one number is expected.
- **The same output on every run** of one build, scripts included.
- **Lua.** Each module has its own globals. All scripts of a compile
  share one budget of instructions and memory, counted and not timed. A
  call may pass any number of arguments. `cadml.path` keeps every digit;
  it rounded to six.
- **Limits** on file size, nesting, loop counts, triangles and boolean
  operands: [language.md §16](docs/spec/language.md#16-limits).

### Tools

- Every tool but the language server takes `--param name=value`, prints
  diagnostics as `file:line:column: severity[category]: message`, and
  exits with 0, 1 (the design has errors) or 2 (the tool was used
  wrongly).
- `cadmlcheck` reports parts that are not closed solids or are in loose
  pieces, compares the instances of an assembly, says where two parts
  overlap, and checks clearance with `--min-gap`.
- New: `cadmlsection` cuts a design with a plane and writes the
  outlines as SVG or as numbers.
- `cadmlholes` reads the holes off the finished mesh, once for each wall
  they go through, with the depth of material along the axis. Before, it
  listed the cutters, so it missed holes cut by defs and patterns and
  counted cutters that cut nothing. Round holes drawn as an inner outline
  of a `<path>` are not listed.
- `cadmldiff` calls a part equal only if it is the same solid in the
  same place. `--rel-tol` now defaults to 1e-6 and `--com-tol` is gone.
- `cadmlwalls` measures square to each face, says where the thinnest
  wall is, and finds thin webs between flat faces.
- `cadmltopo` no longer prints a volume for each element: the number
  depended on where the part stood.
- `cadmllsp` publishes what the compiler and the engine report, not
  only the parser.
- `cadmlstl` writes millimetres for documents that declare 0.4, and
  refuses a `--header` that begins with `solid`.
- WebAssembly: no binding throws; the STL of each part of a scene and
  `texture.scale` are in millimetres for documents that declare 0.4.

### Compiled files

- Compiler output starts with `version` and the line `compiled`. `src`
  attributes and the `<sources>` table are believed only there.
- Compiling a `.fcadml` again gives the same bytes.
- An import, an `<stl src>` or a `texture` that leaves the entry file's
  folder is refused, and a texture must be a PNG or JPEG by content.

### Examples and documentation

- All examples declare `version 0.4` and pass `cadmlcheck` without
  warnings.
- New pages: [Writing CADML](docs/writing-cadml.md), the one page to
  read before writing a part; [Check a part](docs/check-a-part.md);
  [Upgrading to 0.4](docs/upgrading-to-0.4.md). Whole files printed in
  the documentation are compiled by the tests.

## 0.3.1 (2026-12-26)

Security fixes; the language stays at 0.3.

- A bad `<source id>` is an error; it could crash the parser or write
  out of bounds.
- `print` and `warn` in a script do nothing; they wrote to the host's
  stdout and stderr.
- `<stl>` reads only `.stl` files that hold a mesh, and `import` only
  `.cadml`, `.fcadml` and `.lua` files, also through a link.

## 0.3.0 (2026-09-15)

`texture`, `texture-data`, `texture-type` and `texture-scale` on
`<part>` and `<def>`.

## Before 0.3.0

Version 0.2 of the language added `<stl>`; 0.1 was the first.
