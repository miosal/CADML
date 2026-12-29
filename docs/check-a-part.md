# Check a part

A file that compiles is not yet a part that is right. Each tool answers
one question about what was built. All of them read the `.cadml` file;
none needs a screen.

| Question | Tool |
|---|---|
| Does it compile, is every part one closed solid, do parts overlap? | `cadmlcheck file.cadml` |
| Is there at least this much clearance? | `cadmlcheck --min-gap 0.2` |
| How big is it? | `cadmlbounds` |
| What is its volume, surface, mass, centre of mass, inertia? | `cadmlmass [--material steel]` |
| Which holes does it have, how deep, through, blind or closed? | `cadmlholes` |
| How thin is the thinnest wall, and where? | `cadmlwalls` |
| What does it look like inside? | `cadmlsection --plane xz --at 0 [--text]` |
| How far apart are these two features? | `cadmltopo`, then `cadmlmeasure --min-distance A:B` |
| What did my edit change? | `cadmldiff old.cadml new.cadml` |
| What if this param were different? | any tool, `--param name=value` |

`cadmlstl -o part.stl` and `cadml3mf -o part.3mf` write the mesh.
`cadmlstl -p NAME` (repeatable) writes only the parts named, for one
file per part.

`OK` from `cadmlcheck` means nothing was found, not that the part is the
one you meant: look at the volume and a section as well.

## What every tool shares

- `--param name=value` (repeatable) uses the value in place of the one a
  `param` line of the entry file gives. Params derived from it follow;
  its `min` and `max` still apply; a name the file does not declare is an
  error. `cadmldiff` applies it to the second file only, so
  `cadmldiff a.cadml a.cadml --param wall=3` shows what `wall` changes.
- Diagnostics go to stderr as `path:line:column: severity[category]: message`.
  The path is the file the mistake is in, which may be an imported one.
- Lengths are in the file's `units`, except that `cadmlmass` always
  answers in millimetres.
- Exit codes: **0** fine, **1** the design has errors, **2** the tool was
  used wrongly (unknown option, missing file, an option value that is not
  a number, unknown `--part`). `cadmlcheck` and `cadmlbuild` also exit 1
  for an overlap, for a gap that is too small or could not be measured,
  and with `--strict` for any warning. `cadmldiff` exits 1 when the
  designs differ.
- `--quiet` (`cadmlcheck`, `cadmlbuild`) prints the findings without the
  summary line.

## What the checks cover

- **Closed solid.** Every edge of the mesh must join two triangles that
  face the same way, and the volume must be positive; a surface that
  encloses next to nothing, such as the hull of flat shapes, is reported
  too. An error in a file that declares `version 0.4`, a warning before.
- **Loose pieces.** A part whose material is in more than one piece is a
  warning. Pieces that meet only along an edge are loose. An assembly is
  judged instance by instance.
- **Sheet of no thickness.** Two solids joined face on face can leave
  one between them. A warning that gives a point on it; let the solids
  overlap.
- **Overlap.** Every pair of parts, and every pair of instances directly
  inside an `<assembly>`, is intersected. Shared volume is reported with
  the box that contains it; parts that only touch are clean. A small
  overlap is accepted with `interference-tolerance` in the file or
  `--tolerance 0.01mm3`; `<connect allow-interference="true">` excuses
  the two instances it joins. Instances inside an imported sub-assembly
  are not compared from outside: check that file itself. The check stops
  with an error after 10 000 pairs whose boxes overlap, or 200 reports.
- **Gap** (`--min-gap`). Pairs closer than the length given are reported
  with the distance and the closest point; a gap of just that length
  passes. A pair that touches somewhere
  is "not measured", counted in the summary, and the tool exits 1: its
  clearance elsewhere has to be read from a section. Round fits measure
  up to 0.005 mm tighter than drawn, because a round hole is a polygon
  inside the true circle: draw a little more than the gap you ask for.
- **Holes.** `cadmlholes` reads the finished mesh. A hole is listed once
  for every wall it goes through; the wider step of a counterbore is a
  row of its own. A hole that another solid closes is `blind`, or
  `closed` when it has no mouth left. The depth is the cylinder's length in the material,
  without a countersink, and `mouth at` is the middle of its open end.
  Only holes cut by an extruded `<circle>` are listed, not circles drawn
  into a profile, inner outlines of a `<path>`, revolved bores or notches of less than half a turn. A
  `<circle segments="6">` is listed as a round hole of its corner
  diameter. A warning counts the cuts by a `<circle>` that are not
  round, such as one under `scale(2, 1, 1)`.
- **Walls.** `cadmlwalls` measures square to the surface from every
  triangle. Beside a sharp edge the thickness goes to zero, so read `min`
  with `min at`. A part with very many triangles is sampled, and a
  warning says so.
- **Diff.** `cadmldiff` matches parts by name; `differs` is the volume
  that is in one design and not in the other, so a part that was only
  moved is `CHANGED` too. Colours and textures are not compared. The
  units are those of the first file.

A flat `.fcadml` file does not record which parts were assemblies, so
check the `.cadml` source.

## A worked example

`examples/peg-in-hole` is a square peg in a square cavity that is 0.2 mm
wider, so 0.1 mm is free on each side.

```
$ cadmlcheck peg-in-hole.cadml

OK - 0 error(s), 0 warning(s), 0 interference report(s), 2 part(s)
```

With a negative clearance the parts overlap, by the skin of the peg over
the block's height:

```
$ cadmlcheck peg-in-hole.cadml --param clearance=-0.1
error[interference]: `block` overlaps `peg` by 29.85 mm^3, within x -5 to 5, y -5 to 5, z 0 to 15

ISSUES - 0 error(s), 0 warning(s), 1 interference report(s), 2 part(s)
```

A quarter of a millimetre of clearance is not there:

```
$ cadmlcheck peg-in-hole.cadml --min-gap 0.25
error[gap]: `block` is 0.1 mm from `peg` at (5, -5.05, 0), closer than 0.25

ISSUES - 0 error(s), 0 warning(s), 0 interference report(s), 1 gap report(s), 2 part(s)
```

A level cut at z = 10 shows the block's 10.2 mm square hole and the peg
in it. Without `--text` the same command writes an SVG. A plane that lies
in the top face of a part shows nothing of it: cut a little below.

```
$ cadmlsection peg-in-hole.cadml --plane xy --at 10 --text
part `block` at z = 10: 2 outline(s), area 795.960 mm^2
  outer  x -15.000 to 15.000  y -15.000 to 15.000  area 900.000  4 points
  hole   x -5.100 to 5.100  y -5.100 to 5.100  area 104.040  4 points
part `peg` at z = 10: 1 outline(s), area 100.000 mm^2
  outer  x -5.000 to 5.000  y -5.000 to 5.000  area 100.000  4 points
```

`cadmltopo` lists each element that left faces on a part, with an id and
the line it was written at; `cadmlmeasure` takes two of those ids. Here
5 is the cutter of the cavity and 9 the peg. Ids change when the file is
edited.

```
$ cadmltopo peg-in-hole.cadml
  ...
    5       extrude       (unnamed)                      8         612.000  peg-in-hole.cadml:19:2
  ...
    9       extrude       (unnamed)                     12        1000.000  peg-in-hole.cadml:29:2
$ cadmlmeasure peg-in-hole.cadml --min-distance 5:9
[0] min-distance  element_a=5 element_b=9
      distance 0.100 mm
      from 5.000, -5.100, 0.147  to 5.000, -5.000, 0.147
```
