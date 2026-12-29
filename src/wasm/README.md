# CADML → WebAssembly

A WebAssembly build of CADML's pipeline (parse → bundle → evaluate →
STL / 3MF), exposed to JavaScript via embind. Lets a
browser-side caller compile `.cadml` and export geometry with **no
filesystem access** — multi-file projects come in through the
in-memory provider (`compile_in_memory`).

This is the **`wasm` build target of the one CADML project** — the same
root `CMakeLists.txt` builds either the native toolchain (`--preset
default`) or this module (`--preset wasm`), selected by the toolchain.
There is no separate CMake project here; this directory just holds the
embind wrapper (`cadml_wasm.cpp`) and the node test. The native build
never compiles anything under `if(EMSCRIPTEN)`, so it is unaffected.

## Prerequisites

- **emsdk** (Emscripten). Verified with 5.0.7.
- **ninja** (emsdk can install it: `emsdk install ninja-git-release-64bit`).

All dependencies are fetched (FetchContent) — no prior native
configure is required. The first configure clones + builds everything
(Manifold, Clipper2, pugixml, miniz, Lua, …) and takes ~10 min.

## Build

Activate the emsdk environment first so `EMSDK` is set and `emcc` / `ninja`
are on `PATH`, then use the `wasm` preset:

```bash
# 1. Activate emsdk (sets EMSDK + PATH). Do this once per shell:
#      Windows:   C:\path\to\emsdk\emsdk_env.bat
#      Linux/Mac: source /path/to/emsdk/emsdk_env.sh

# 2. Configure (FetchContent clones the deps on first run):
cmake --preset wasm

# 3. Build — plain `cmake --build`, NOT emcmake (the Emscripten toolchain
#    is already baked into the build dir by the preset):
cmake --build build/wasm
```

Output: `build/wasm/cadml.js` (~40 KB glue) + `build/wasm/cadml.wasm`
(~1.2 MB, ~470 KB gzipped — what a browser actually downloads),
size-optimized with `-Oz` + `-sFILESYSTEM=0`. (The native build lives in
a sibling per-OS tree — `build/Windows`, `build/Linux`, `build/Darwin` —
so the two never share a directory.)

> The preset locates the Emscripten toolchain via the `EMSDK` environment
> variable and uses the Ninja generator (so `ninja` must be on `PATH` —
> `emsdk_env` adds the bundled copy). If your emsdk doesn't put ninja on
> `PATH`, pass it: `cmake --preset wasm -DCMAKE_MAKE_PROGRAM=/path/to/ninja`.

## Test

```bash
cd src/wasm && node test_cadml_wasm.cjs   # expect ALL PASS
```

Exercises the full pipeline: single-file compile → `.fcadml`, STL export
(triangle-count + framing check), 3MF export (ZIP-magic check), the
multi-file in-memory project path, the per-part scene API with a
binary texture file, and clean error reporting.

## JS API (embind)

```js
const createCadml = require('../../build/wasm/cadml.js');
const M = await createCadml();

// Single file:
const { ok, fcadml, errors, warnings } = M.compileSource(srcString);
const stl = M.exportStlFromSource(srcString);   // Uint8Array | null
const mf  = M.export3mfFromSource(srcString);   // Uint8Array | null

// Multi-file project (imports resolve by path key, no filesystem; every
// file lies in the entry's folder or below it, as on a disk):
const files = [ { path: 'lib.cadml', contents: '...' },
                { path: 'main.cadml', contents: 'import "lib.cadml" ...' } ];
const r    = M.compileProject(files, 'main.cadml');
const stl2 = M.exportStlFromProject(files, 'main.cadml');

// Scene: one compile + evaluation, surfaced per top-level <part> so a
// viewer can colour and texture each part. A file's `contents` may be
// a Uint8Array — that is how the PNG/JPEG a `<part texture="…">`
// names gets in; the bundler inlines it.
const scene = M.sceneFromProject(
  [ ...files, { path: 'brick.png', contents: pngBytes } ], 'main.cadml');
// { ok, errors, warnings,
//   parts: [ { name, color, stl: Uint8Array,
//              texture: null | { mime, bytes: Uint8Array, scale } } ] }
// `scale` is the size of one tile; CADML meshes carry no
// UVs, so the consumer maps the image by projection (triplanar).
const scene1 = M.sceneFromSource(srcString);   // single-file form
```

`errors` and `warnings` are text, one message per line, without file
or position. From `version 0.4` what cannot be built as written is in
`errors` and `ok` is false; in an older document the same text is in
`warnings`.

Every STL (`exportStlFromSource`, `exportStlFromProject`, and the `stl`
of each part of a scene) is in millimetres for a document that declares
0.4, and in document units for an older one. `texture.scale` is in the
same units as the STL beside it.

No binding throws. When something goes wrong, an argument of the wrong
type included, the compile functions return `ok: false` with the reason
in `errors`, the export functions return `null`, and the scene functions
return `ok: false`, the reason, and no parts.

An evaluation cannot be interrupted from outside and a boolean on large
solids can take long, so run the module where it can be ended: a worker
in a page, a child process under node.

## Notes

- **Dependency pins.** FetchContent resolves exact refs: Manifold v3.3.2,
  pugixml v1.15, Clipper2 1.5.4, miniz 3.0.2, Lua 5.4.7, and
  rapidjson / picosha2 pinned to specific commits (the released rapidjson
  1.1.0 tag predates modern-clang fixes). These are
  shared with the native build via `cmake/CadmlDependencies.cmake`.
- **Serial Manifold** (`MANIFOLD_PAR=OFF`) — single-threaded CSG. Browser
  threads (pthreads + SharedArrayBuffer + COOP/COEP headers) are a later
  optimization, not needed for correctness. The native build runs Manifold
  parallel (TBB); that is the one toolchain-gated difference.
- **Exception model:** `-fwasm-exceptions` (modern; needs Chrome 95+ /
  Firefox 100+ / Safari 15.2+ / Node 17+). Manifold's own CMake selects
  the same, so the ABI is consistent.
- **CI:** `.github/workflows/wasm.yml` builds + runs the node test on a
  Linux runner (emsdk 5.0.7).
```
