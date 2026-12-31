# Examples

A set of `.cadml` files, each showing one part of the language. All
declare `version 0.4` and pass `cadmlcheck` with no warnings; the tests
compare their volume and size with `tests/examples/example-metrics.txt`.

```bash
cadmlcheck hex-bolt/hex-bolt.cadml                     # compile and check
cadmlc hex-bolt/hex-bolt.cadml -o hex-bolt.fcadml      # compile to flat
cadmlstl hex-bolt/hex-bolt.cadml -o hex-bolt.stl       # write an STL, in millimetres
```

## Index

| Example | Demonstrates |
|---|---|
| [`demo-l-bracket/`](demo-l-bracket/) | One L-shaped `<path>`, extruded. The smallest file. |
| [`angle-bracket/`](angle-bracket/) | Basic extrude + difference for a sheet-metal-style bracket. |
| [`flange/`](flange/) | Stacked-extrude flange disc with a `<pattern type="circular">` bolt-hole pattern. |
| [`de-laval-nozzle/`](de-laval-nozzle/) | Pure revolve of a complex `<path>` profile. |
| [`v-belt-pulley/`](v-belt-pulley/) | Revolve + grooved profile (V-belt cross-section). |
| [`hex-bolt/`](hex-bolt/) | Union of extrudes + helical thread via `<sweep>` over `<helix>`. Exercises most of the language surface in one file. |
| [`hex-nut/`](hex-nut/) | Pair to hex-bolt: helical internal thread with the cutter apex pointing outward. |
| [`compression-spring/`](compression-spring/) | `<sweep>` of a `<circle>` along a `<helix>` — the simplest non-trivial swept geometry. |
| [`compressor/`](compressor/) | Lua-driven centrifugal compressor wheel: bell-shaped revolve + backswept blades via `<for>` + `<extrude>` of generated `<path>` data. |
| [`gear/`](gear/) | Involute spur gear teeth driven by a Lua module computing per-tooth flank points. |
| [`mitered-frame/`](mitered-frame/) | `<cut>` operator to miter four extruded bars into a closed picture-frame. |
| [`peg-in-hole/`](peg-in-hole/) | Two top-level `<part>`s positioned by arithmetic transforms — peg sits in a square cavity. `cadmlcheck --min-gap 0.1` confirms the clearance. |
| [`demo-sweep/`](demo-sweep/) | Minimal `<sweep>` over a hand-authored helix. |
| [`demo-star/`](demo-star/) | Concave 10-vertex star traced with relative-coordinate `<path>` (lowercase `l` + `z`). |
| [`demo-svg-curves/`](demo-svg-curves/) | SVG-path subset features (`C`, `Q`, `A` curves). |
| [`demo-svg-import/`](demo-svg-import/) | The `<svg>` wrapper element with a y-flipped path paste-in. |
| [`showcase-cut-rx-symmetric/`](showcase-cut-rx-symmetric/) | `<rect>` with `rx` (rounded corners) inside a `<cut>` chain. |
| [`showcase-hull/`](showcase-hull/) | `<hull>` of two extruded sections — easier than `<loft>` for convex transitions. |
| [`showcase-path/`](showcase-path/) | `<path>` profiles: repeated line-to, relative coordinates, a concave star, and holes written as sub-paths. |
| [`showcase-fillet-chamfer/`](showcase-fillet-chamfer/) | Six side-by-side blocks for `<fillet>`, `<chamfer>`, and `<shell>`: all edges, edges chosen by a selector, composed, and the open-cap shell. One modifier element per block. |
| [`propeller/`](propeller/) | 5-inch drone propeller: a 12-station polyhedral `<loft>` of Lua-computed Clark-Y airfoil sections, hub + bore, three blades via `<pattern>`. The blade roots start inside the hub, so the union is one solid. |
| [`stl-import/`](stl-import/) | `<stl src>`: an imported mesh used as a solid, alone (`apple.cadml`) and joined to CADML geometry (`lollipop.cadml`). |
| [`caster-wheel/`](caster-wheel/) | Multi-file assembly: a fork, axle, and wheel imported from their own files and emitted as three separately-coloured top-level `<part>`s. |
| [`showcase-texture/`](showcase-texture/) | `<part texture="…" texture-scale="…">`: two parts sharing one `checker.png` at different tile sizes next to a colour-only cube. Textures are appearance only; the metrics of every part are unchanged by them. |
| [`bolt-on-plate/`](bolt-on-plate/) | `<assembly>` with nested `at`/`port` mating: a bolt's `head-seat` port mates a plate's `hole` port and the compiler works out the placement. An assembly compiles to one part; where each part needs its own colour, follow `caster-wheel/`. |

## Where to start

`demo-l-bracket/` for the shape of a file, `flange/` for a bolt circle,
`v-belt-pulley/` for a revolve, `compression-spring/` for a sweep, then
`hex-bolt/` for most of the language in one file. `gear/`, `compressor/`
and `propeller/` compute their curves in Lua. `peg-in-hole/`,
`bolt-on-plate/` and `caster-wheel/` have more than one part.

The rules are in [Writing CADML](../docs/writing-cadml.md).
