# Exporters

All of them take a `FlatEvalResult` and throw `std::runtime_error` on a
mesh that is not well formed or a file that cannot be written.

## Binary STL

`cadmlstl`, `write_stl_binary`. An 80-byte header (`CADML`, or
`--header TEXT`), the number of triangles, then 50 bytes per triangle:
normal, three points, two zero bytes; 32-bit floats, little-endian.

- **Units.** STL has none, and slicers read millimetres. For a document
  of 0.4 or later every coordinate is written in millimetres; an older
  document is written in its own units. `stl_scale(doc)` gives the factor
  to pass to `write_stl_binary`. The WebAssembly functions do the same,
  the STL of each part of a scene included.
- **Normals** are computed from the triangle.
- **Parts.** The format has no parts: all are written into one file.
  `cadmlstl -p NAME` writes only the parts named.
- Some readers take a file that begins with `solid` for a text STL, so
  `cadmlstl` refuses such a header. Text STL is not written.

## 3MF

`cadml3mf`, `write_3mf`. A ZIP package with the model in
`3D/3dmodel.model`.

- Each part is an object of its own with its name and colour, so a slicer
  can treat parts separately.
- Units are recorded: those of the file, or `--units`.
- Points are shared between triangles, so files are smaller than STL.
- `--title` sets the title, by default the name of the entry file.
- The materials and production extensions are not used, and textures are
  not written.

The same input gives the same bytes in `3D/3dmodel.model`. The ZIP around
it holds the time of writing: to compare or sign files, hash the model
entry.

## glTF

`export_gltf` returns a glTF 2.0 document as one JSON text with the
binary buffer embedded as base64. It is a library function; no tool
writes glTF.

- One node and one mesh per part, in document units, z up.
- A part's colour becomes a material with only `baseColorFactor`,
  converted from sRGB to linear. Equal colours share a material; a part
  without a colour has none.
- Normals are left out unless the mesh has some, so viewers shade flat.
- With `include_source_extras` (the default) each node has
  `extras: { source, line }`: the file and line of its `<part>`.
- Textures are not written: meshes have no texture coordinates. A host
  finds the image in `FlatEvalResult::Part::texture` and projects it
  ([language.md §5.1](spec/language.md#51-structure)).

## Another format

Read name, colour and mesh from `FlatEvalResult::parts`, check the
indices before writing, and offer a stream and a path overload like the
others. `triangle_node` leads from a triangle to its source line.
