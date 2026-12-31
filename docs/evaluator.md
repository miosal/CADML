# Evaluator

How the engine turns a flat document into solids, for people who work on
`src/engine/`. What each element means is in
[language.md §5](spec/language.md#5-elements).

## 1. Contract

```cpp
FlatEvalResult evaluate_flat(const Document& doc, const EvalOptions& = {});
```

The document comes from the compiler: loops, imports, assemblies and
script calls are gone. Params, expressions over them, defs and bare
instances (`<bolt/>`) are still there and are worked out here.

The result has one `Part` (name, colour, texture, mesh) per `<part>`, in
document order, and the world transform of every node visited. When there
are errors the parts are incomplete and not to be used; after a limit or
a cancel there are none.

The function reads no files and keeps no state between calls.

## 2. The walk

Each part is built from the leaves up. `eval_2d` gives a profile,
`eval_sketch` a section of a loft, `eval_node` a mesh. An instance is
evaluated as its def, with the values passed to it. Children of a part or
group that overlap are united; those that do not are put side by side.

An element that reports an error hands on no solid.

## 3. Curves

A curve of radius `r` is cut into pieces whose middle is at most `s`
inside it:

```
from 0.4:    s = 0.005 mm in the document's units
             N = π / acos(1 − s/r), rounded up to a multiple of 4, from 8 to 1024
before 0.4:  s = 0.005 document units, N from 8 to 256 (32 for revolve and sweep)
```

`r = 4 mm` gives 64 sides, `r = 50 mm` 224. A revolve uses the profile's
greatest distance from the axis, a sweep the outer edge at the wide end
of the helix. Bezier curves are halved until each piece is within `s` of
its chord, at most 8 times.

Under a transform that scales, the largest stretch counts.

The corners lie on the true curve, so the bounding box of a circle can
fall short by up to `s`.

## 4. Solids

- **Extrude, revolve, sweep, loft** triangulate the profile for the caps
  and join rings of points with quads. A clockwise profile is reversed
  first. Triangles are flipped again under a transform that mirrors.
- **Booleans and hull** are done by
  [Manifold](https://github.com/elalish/manifold) on triangle meshes. Its
  decisions are consistent under rounding, so it does not fail on
  difficult input. It does not merge faces that nearly coincide: solids
  that only touch can keep a sheet of triangles between them, which is
  why the language asks for overlaps.
- **Fillet, chamfer and cut** build cutters from the edges or the bounds
  of the solid and subtract them.

There are no analytic surfaces: a sphere is a polyhedron, and a flat face
may be split into many triangles after a boolean.

## 5. Which element made a triangle

`FlatMesh::triangle_node` holds, for each triangle, the node that made
it: the 3D element, not its profile. Booleans keep it, and the wall of a
hole belongs to the cutter. Picking a face in a viewer, `cadmltopo` and
`cadmlholes` rest on this.

## 6. Cache, limits, stopping

- `EvalOptions::cache` keeps the mesh of a def, so that the same def with
  the same values at the same scale is built once. It serves one
  document and is emptied when the text differs. A def that reported
  anything is not kept, so a hit hides no diagnostic.
- `EvalOptions::limits` holds the limits on triangles, solids given to
  booleans, path points and depth ([language.md
  §16](spec/language.md#16-limits)). A solid is counted when it is made,
  and the result of a boolean or of joining overlapping children is a
  new solid; the groups, instances and parts around it do not count it
  again.
- `EvalOptions::cancel` points at a flag another thread may set. It is
  read before each element.

Neither interrupts one boolean, which for a hostile file can take tens of
seconds and about 2 GB before the triangle limit is reached. Run files
from strangers in a process that can be ended.
