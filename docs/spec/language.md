# CADML 0.4 specification

CADML (CAD Markup Language) describes solid models as text: a few lines
of settings and params, then XML elements. This page is **normative**. To
write a part, [Writing CADML](../writing-cadml.md) is enough.

A sample that starts with a `version` line is a whole file and compiles
as printed. The others are fragments.

**Errors.** "Is an error" means an error in a file that declares 0.4, and
a warning with the same text in one that declares an older version. Where
it is an error in every version, the text says so or §15.4 lists it.

Companion pages, normative for their subject as far as this page does
not say otherwise: [expressions](expressions.md), [path
data](svg-subset.md), [coordinates and units](coordinate-system.md). The
scripts' library and limits are in [Lua embedding](../lua-embedding.md).

## 1. Overview

### 1.1 Two kinds of file

- **`.cadml`** is what people and programs write. It may import other
  files, hold assemblies and loops, and call Lua.
- **`.fcadml`** is the flat form the compiler makes of it (§10): one
  file, no imports, loops or assemblies. The engine builds solids from
  it.

Every tool takes a `.cadml` and compiles it itself. A `.lua` file is a
module of functions, reached by `import`.

### 1.2 Principles

1. **Exact dimensions.** `<fillet radius="2"/>` gives a fillet of 2 or an
   error. Geometry that cannot be built as written is never replaced by
   something else.
2. **Composition over generality.** Where a modifier cannot handle a
   shape, build the shape from simpler pieces.
3. **Traceable.** Every solid leads back to the line that made it.

## 2. File structure

### 2.1 Shape

```
# frontmatter: one statement per line
version 0.4
units mm
import "y.lua" as y
param a = 10
param b = a * 2 (min=5, max=100)

<!-- body: XML -->
<def name="..."> ... </def>
<script lang="lua"> ... </script>
<part name="..."> ... </part>
```

### 2.2 Exports

A file exports its top-level `<part>`s and `<assembly>`s, one or more. A
file with none is an error in every version: there is nothing to build
or import.

Give each export a unique `name`; two of one name are an error in every
version. The file's name does not count as a name; a part without one is
listed with an empty name. Each export becomes one output part.

### 2.3 Where the frontmatter ends

The first `<` in the file ends the frontmatter, also when it begins an
XML comment. The frontmatter has its own comments (§3.6). `<?xml ...?>`
is an error in every version.

XML comments are allowed in the body and are dropped by the compiler.
Text in the body that is in no attribute, `<script>` or comment is an
error; for a `param`, `import` or setting line found there, the message
says to move it above the first `<`.

### 2.4 No root element

The elements of the body stand side by side. There is no element around
them.

### 2.5 Encoding

Files are UTF-8; a byte-order mark is accepted. Bytes that are not UTF-8,
control characters other than tab and line break, and U+FFFE and U+FFFF
are an error; in an older file they are read as spaces.

### 2.6 Line endings

LF and CRLF. Line numbers count from 1.

### 2.7 Coordinate system

Right-handed, z up, angles in degrees, lengths in the file's `units`
([coordinates and units](coordinate-system.md)).

### 2.8 Names

The names of parts, assemblies, defs, params, ports, imports and loop
variables, and `id`s, match `[a-z][a-z0-9-]*`: lowercase ASCII letters,
digits and hyphens, starting with a letter. For params and import aliases
a breach is an error in every version. Lua names follow Lua's rules
(§8.2).

A port's name is unique in its part, a param's in its element.

## 3. Frontmatter

### 3.1 Statements

| Statement | Examples |
|---|---|
| Setting | `units mm`, `description "..."` |
| Import | `import "x.cadml" as y` |
| Param | `param d = 10 (min=3, max=30)` |

Anything else is an error in every version.

### 3.2 Order

Settings, then imports, then params. A setting further down is a warning,
an import below a param an error. Params are evaluated from top to bottom
(§3.5).

### 3.3 Settings

| Keyword | Value | Default | Meaning |
|---|---|---|---|
| `version` | `0.4` or `0.4.0` | required | The version the file is written for (§15) |
| `units` | `mm` `cm` `m` `in` `ft` | `mm` | The unit of every length in the file |
| `description` | quoted text | empty | For people |
| `tags` | quoted text, separated by spaces | empty | For search |
| `catalogue-version` | text | empty | For catalogue parts; not checked |
| `interference-tolerance` | volume | `0` | Overlap that `cadmlcheck` accepts: a number with `mm³`, `cm³`, `m³`, `in³` or `ft³` (or `mm^3`, …), such as `0.01 mm³`, or without, in the cube of `units` |
| `compiled` | none | absent | Written by the compiler (§10.2); not for authored files |

A setting written twice is an error in every version.

### 3.4 Imports

```
import "<path>" [as <alias>]
```

The path is relative to the importing file; `ctl/...` is the folder `ctl`
beside the entry file. Without `as`, the alias is the file name without
folder and extension.

| Extension | Gives |
|---|---|
| `.cadml` | Its exports as elements: `<alias/>`, or `<alias.part/>` when there are several |
| `.lua` | Its functions, as `{alias.name(...)}` (§8.3) |

Any other ending is an error in every version.

Every file of a document lies in the entry file's folder or below it. A
path that leaves that folder (`../` from the entry file, an absolute
path, a link that points outside) is an error in every version, for
`import`, `<stl src>` and `texture` alike. So are a missing file and a
file that imports itself, directly or through others. A `.lua` file
cannot import.

### 3.5 Params

```
param <name> = <expression> [(min=<number>, max=<number>)]
```

The value is an [expression](expressions.md) over the params above it,
with or without braces. A reference to a param further down is an error
that names its line. Declaring a param twice is an error; in an older
file the later line holds.

A default may call a script function. Such calls are made before loops
are unrolled, so the param may set a count; the result must be a finite
number. When a param that the call reads gets another value, on an
instance or from `--param`, the call is made again.

`min` and `max` are inclusive bounds, literal numbers. They hold for
every value the param ends up with, in each use that is drawn: the
default, a value worked out from other params, one passed by an instance
or by a tool's `--param`. A passed value outside them is an error in
every version; a default or a worked-out value outside them, and `min`
above `max`, only from 0.4.

### 3.6 Comments

`#` to the end of the line. Blank lines and indentation mean nothing.

## 4. Body

### 4.1 Top level

Any number of `<def>` and `<script>` elements and at least one `<part>`
or `<assembly>`, in any order.

### 4.2 Vocabulary

An element is a built-in (§4.3), an import alias or a `<def>` of this
file. Any other name is an error that names the nearest one, when there
is one close by.

### 4.3 Built-in names

31 names are reserved and cannot be used for a `<def>` or an import, an
error in every version:

- Structure: `part`, `def`, `assembly`, `connect`, `port`, `group`,
  `script`, `for`, `svg`
- 2D: `circle`, `rect`, `path`, `sketch`
- 2D to 3D: `extrude`, `revolve`, `sweep`, `loft`, `helix`
- Mesh: `stl`
- Booleans: `union`, `difference`, `intersect`, `hull`
- Modifiers: `fillet`, `chamfer`, `shell`, `cut`, `pattern`
- Data: `param`, `sources`, `source`

The names and attributes are those of the version the file declares
(§15.2): `stl` is free in a `version 0.1` file, and a file older than
0.3 that uses the `texture` attributes is told to raise its `version`,
in every version an error.

### 4.4 Collisions

Defs, imports and built-ins of a file share one set of names, each used
once. Two defs of one name are an error in every version; §9.5 says what
an import that collides does in an older file.

### 4.5 Instances

`<bolt/>` draws the def or import `bolt`. Attributes set its params
(§6.7), except `id`, `at` and `port`, which place it in an assembly (§6).

### 4.6 Element attributes

| Type | Written as |
|---|---|
| Number | A literal, or one `{expression}` with an optional sign before it |
| Vector | Three numbers separated by spaces, or an axis alias (§7.4) |
| Path data | [SVG path data](svg-subset.md) in which numbers may be expressions, or an expression that returns the text |
| Transform | Below |
| Selector | §13 |
| File | A path, read like an `import` (§3.4) |
| Boolean | `true` or `false` |

An attribute the element does not have, a required one that is missing
or empty, and a value of another type are errors. In a number, `10mm`,
`1,5`, `2 3`, `{w}{w}` and `{w}5` are such errors, wherever it stands:
an attribute, a `param` line, a value passed to an instance or to
`--param`, a value of `<for>`. An older file is read as before, with a
warning.

**An element that stands where it is not read is an error** that says
where it belongs: a 2D shape directly in a part, group or boolean, a
`<sketch>` outside a `<loft>`, a `<port>` inside an `<extrude>`,
anything inside a `<rect>`, a `<def>`, `<script>` or `<assembly>` that
is not at the top level.

#### Transforms

`transform` on a `<group>` is one or more of these, separated by spaces:

| Operation | Meaning |
|---|---|
| `translate(x, y, z)` | Move |
| `rotate(deg, ax, ay, az)` | Turn about the axis `(ax, ay, az)` through the origin, right-handed |
| `scale(sx, sy, sz)` | Scale about the origin; no factor may be 0 |
| `mirror(nx, ny, nz)` | Reflect in the plane through the origin with that normal |

Each takes exactly the arguments shown, numbers or expressions in braces:
`rotate(90)`, `translate(x, y)` and `rotate(90, x)` are errors. Arguments
may be separated by spaces instead of commas.

The rightmost operation is applied first:
`translate(10, 0, 0) rotate(90, 0, 0, 1)` turns the child about the
origin and then moves it.

## 5. Elements

In the headings, `[attr=value]` is an optional attribute with its
default.

### 5.1 Structure

#### `<part [name=""] [color=""] [texture=""] [texture-scale=""]>`

A solid, exported by the file. Its children (solids, groups, instances)
are joined; `<port>`s may stand among them. A part that holds no geometry
is an error, and so is an `<assembly>` without an instance.

`color` is `#RRGGBB`, `#RGB` or one of `aqua`/`cyan`, `black`, `blue`,
`fuchsia`/`magenta`, `gray`/`grey`, `green`, `lime`, `maroon`, `navy`,
`olive`, `orange`, `purple`, `red`, `silver`, `teal`, `white`, `yellow`,
in any case. Anything else is an error.

`texture` is a `.png`, `.jpg` or `.jpeg` file, PNG or JPEG by content,
that a viewer lays over every face, repeated every `texture-scale`
document units. Without `texture-scale` the image fits once across the
part's largest extent. It is appearance only: it wins over `color` where
it is shown, and changes no geometry, check or export. In compiled
output the image is embedded, as `texture-data` (base64) and
`texture-type` (`image/png` or `image/jpeg`); a file may also be written
that way. Both forms at once, `texture-data` without `texture-type`, and
a type or scale without an image are errors in every version.

Meshes carry no texture coordinates. A viewer projects the image by
position and normal (triplanar). A body with two textures is two parts.

#### `<def name="" [color=""] [texture=""] [texture-scale=""]>`

A reusable solid, at the top level, drawn by `<name/>` in this file only.
It holds what a part holds, and `<param>`s. A def with ports can be
placed in an `<assembly>` of its file. A def is a solid: it cannot stand
in for the 2D profile of an `<extrude>`.

A part without a colour or texture of its own takes that of the first
instance in it that has one.

#### `<param name="" value="" [min=""] [max=""]>`

A param of the `<def>` around it. `value` is the default, an expression
over the def's params above it and the file's params. `min` and `max` are
as in §3.5.

```
version 0.4

param plate-t = 6

<def name="hole">
  <param name="r" value="3" min="1" max="10"/>
  <extrude height="{plate-t + 2}"><circle r="{r}"/></extrude>
</def>

<part name="plate">
  <difference>
    <extrude height="{plate-t}"><rect x="-20" y="-10" width="40" height="20"/></extrude>
    <group transform="translate(-10, 0, -1)"><hole/></group>
    <group transform="translate( 10, 0, -1)"><hole r="5"/></group>
  </difference>
</part>
```

#### `<assembly [name=""]>`

Instances of imported parts and local defs, placed by their ports (§6).
It stands at the top level of a file and compiles to **one part**: the
instances become groups in it and keep no colour of their own. For bodies
with their own colour or mesh, write several `<part>`s.

It may hold instances, `<connect>`, and `<for>`, `<pattern>` and
`<group transform>` around instances. An instance directly in a `<for>`
may mate like one written out. One inside a `<group transform>` or a
`<pattern>` is placed by it: a mate on it or on its children is an error.
Anything else in an assembly, such as an `<extrude>`, is an error.

An `id` is unique in its assembly. Without one, an instance is known by
its element name, with `#2`, `#3`, … for further ones.

#### `<connect a="<id>.<port>" b="<id>.<port>" [allow-interference="true"]>`

A mate between two instances of an assembly (§6.5).
`allow-interference="true"` lets the two share volume in the eyes of
`cadmlcheck`: a screw in a plate, a press fit. `false` is the default.

#### `<port name="" position="" normal="" [up=""]>`

A mating point on a part or def. It builds nothing.

| Attribute | Meaning |
|---|---|
| `position` | Where it is, in the part's coordinates |
| `normal` | The direction out of the part; not `0 0 0` |
| `up` | A direction in the port's face, which fixes how a mated part is turned about the normal. Not `0 0 0` and not along the normal. Default: `+z` laid into the face, or `+y` when the normal runs along z |

#### `<group [transform=""] [color=""]>`

Moves its children (§4.6) and gives a colour, written as on a `<part>`,
to those that have none.

#### `<svg>`

Flips y (`scale(1, -1, 1)`) for its content (so one inside another flips
it back), so that path data copied
from an SVG file, whose y axis points down, comes out the right way up.
Profiles inside it may be drawn clockwise without a warning.

```xml
<svg>
  <extrude height="4"><path d="M 20,15 L 80,15 80,45 20,45 Z"/></extrude>
</svg>
```

#### `<script lang="lua">`

Lua functions for the expressions of this file (§8.4). All scripts of a
file share their globals. The content is XML text: wrap it in
`<![CDATA[ ... ]]>` when it holds `<`, `>` or `&`.

#### `<for>`

```xml
<for var="i" from="0" to="10" steps="11"> ... </for>
<for var="x" values="-20 0 {w / 2}"> ... </for>
```

Repeats its children with `{i}` set. `steps` is the **number of values**,
evenly spaced from `from` to `to`, both included; with one step the value
is `from`. It is a whole number from 1 to 100 000.

`values` is a list separated by spaces. Each value is a number, a name,
or an expression in braces, and is put in as one value: with `{a + b}`,
`{x * 2}` is twice the sum. Spaces inside braces do not split. In an
older file a value is pasted in as text, with a warning where that gives
another result.

A loop has either `values` or `from`, `to` and `steps`. The bounds are
literals or expressions over params and the variables of loops around it.
A script call cannot stand there: give it to a param.

`{i}` is available in every expression in the body, and as part of an
`id`, `at` or `port`: `id="b{i}" at="b{i - 1}.end"`. There, arithmetic
must give a whole number. The variable must not have the name of a file
param, an error in every version. Inside a loop with the same variable,
the inner one is meant.

### 5.2 2D primitives

#### `<circle [cx=0] [cy=0] r="" [segments=""]>`

`segments` is the number of sides, a whole number from 3 to 4096:
`segments="6"` is a hexagon. Without it the engine chooses:

**Curve accuracy.** Every curve is cut into straight pieces that stay
within **0.005 mm** of it, whatever the `units`: circles, rounded
corners, arcs and Bezier curves, fillets, the turn of a `<revolve>` and a
`<sweep>`. The corners lie on the true curve, so a round hole is a little
narrower than drawn and so is a pin. How faces are split into triangles
is left to the implementation, within this accuracy. A full turn has a multiple of four
sides, from 8 to 1024; curves of one radius get the same.

A document older than 0.4 keeps its facets: 0.005 *document units* for
circles (8 to 256 sides) and paths, 8 steps to a rounded corner, 4 to a
quarter turn of a fillet, 32 to a turn of a `<revolve>` or `<sweep>`.

#### `<rect [x=0] [y=0] width="" height="" [rx=0] [ry=rx]>`

Covers `x` to `x + width` and `y` to `y + height`. To centre it, write
`x="{-w / 2}" y="{-d / 2}"`. `rx` and `ry` round the corners; each is
limited to half the side it lies along.

Widths, heights and radii must be greater than 0; `rx` and `ry` may be 0.

#### `<path d="">`

An outline in [SVG path data](svg-subset.md). End each outline with `Z`.
An outline inside another is a hole. Outlines must not cross themselves
or each other, and none may be drawn twice. `<sweep>`, `<shell>` and `<loft>` take a single outline.

#### `<sketch [plane=xy] [origin="0 0 0"] [rotation=0] [normal=""]>`

A cross-section of a `<loft>`: one 2D primitive placed in space.

| Attribute | Meaning |
|---|---|
| `plane` | `xy`, `xz` or `yz` |
| `origin` | Where the profile's `(0, 0)` lands |
| `rotation` | Turn of the profile about the plane's normal, in degrees, counter-clockwise seen from the tip of the normal |
| `normal` | A normal in place of the one `plane` gives |

A profile point `(px, py)` lands at `origin + px·right + py·up`, with
`right = up × normal`:

| `plane` | normal | `right` (profile x) | `up` (profile y) |
|---|---|---|---|
| `xy` | `+z` | `+x` | `+y` |
| `xz` | `+y` | `−x` | `+z` |
| `yz` | `+x` | `+y` | `+z` |

With `normal`, `up` is the `up` of `plane` (so `+y` unless `plane` is
written too), laid into the new plane. When nothing is left of it, `+z`
is used for `xy` and `+y` for the others. `<sketch normal="+x">` has
`up = +y` and `right = −z`.

### 5.3 2D to 3D

`<extrude>`, `<revolve>` and `<sweep>` take their profile directly: one
`<rect>`, `<circle>` or `<path>`, not in a `<sketch>`, `<group>` or
`<for>`.

#### `<extrude height="" [symmetric=false]>`

From `z = 0` to `z = height`, or from `-height/2` to `+height/2` when
`symmetric="true"`; `height` must be greater than 0. For another direction, turn it with a `<group>`; for
a taper, use `<hull>` or `<loft>`.

#### `<revolve axis="" [angle=360] [segments=""]>`

Turns the profile about the axis `x`, `y` or `z`. For `z` and `y` the
profile is drawn as (distance from the axis, position along it), for `x`
the other way round: (x, distance).

The profile must stay on one side of the axis; it may touch it.

`angle` is from -360 to 360 and not 0. A partial turn about z starts at
`+x` and turns towards `+y`, about y from `+x` towards `-z`, about x from
`+y` towards `+z`; `axis="-z"` turns the other way and keeps the profile
upright. `segments` is the steps in a full turn, 3 to 4096.

#### `<sweep>`

One profile with a single outline, and one `<helix>`, in any order. The
profile stays parallel to the helix's axis: its x points away from the
axis, its y along `+z`, and its `(0, 0)` runs along the helix.

The turns must not run into each other: a profile taller than `pitch` is
an error, and so is one of just that height, unless it meets the next
turn only in a point, as a triangle does. With a `taper` that moves each
turn clear of the last, neither applies. A taper that carries the profile
through the axis is an error.

#### `<helix radius="" pitch="" turns="" [taper=0] [direction="ccw"]>`

The curve of a `<sweep>`, about the z axis; an error anywhere else.

```
x(t) = (radius + taper·t) · cos(2π·t)
y(t) = (radius + taper·t) · sin(2π·t)       negated for direction="cw"
z(t) = pitch·t                              t from 0 to turns
```

It starts at `(radius, 0, 0)`. `ccw` gives a right-hand thread. `taper`
is the change of radius in one turn. `radius` and `turns` must be greater
than 0, `turns` at most 10 000, `pitch` not 0.

#### `<loft>`

Joins two or more `<sketch>`es in order with flat-sided surfaces and caps
the ends. Point `i` of one section is joined to point `i` of the next, so
all sections must have the same number of points. For two convex sections
`<hull>` is simpler.

### 5.4 `<stl src="">`

A triangle mesh as a solid. The file, a binary or ASCII `.stl`, is read in the
document's units; its normals are ignored. At most 1 000 000 triangles.
In compiled output the bytes are embedded as `data`, with
`encoding="base64"`; a file may be written that way too. `src` and
`data` together, or neither, is an error in every version.

A mesh that is not closed is used as it is, with a warning. A triangle
that is there twice is dropped, with a warning. Nothing else is
repaired.

An STL file has no unit. One that `cadmlstl` wrote holds millimetres
(§15.4), so in a file with other `units` put it in a `<group>` that
scales it: `scale({1 / 25.4}, {1 / 25.4}, {1 / 25.4})` for `units in`.

### 5.5 Booleans

- **`<union>`** joins its children. Pieces that do not touch stay
  separate pieces of one part, which `cadmlcheck` reports. Let pieces
  that belong together overlap: whether solids that only touch are joined
  is left to rounding, and a sheet of no thickness can stay between them.
- **`<difference>`** takes the other children away from the first. Let a
  cutter reach past the surface it cuts through, by 1 mm or so: ending on
  it can leave a skin. A cutter that misses is not reported. A part with
  nothing left is an error.
- **`<intersect>`** keeps what all children share.
- **`<hull>`** is the convex hull of its children, one or more. Children
  that lie in one plane are an error.

### 5.6 Modifiers

§12 gives the exact behaviour.

- **`<fillet radius="" [select=all]>`** rounds the edges of a convex
  solid with flat faces.
- **`<chamfer distance="" [select=all]>`** bevels them at 45 degrees. An
  `angle` other than 45 is an error.
- **`<shell thickness="" [open=""]>`** hollows the `<extrude>` of a
  convex outline that is its direct child.
- **`<cut face="" [type=""] [angle=""] [miter=""] [bevel=""]>`** cuts the
  end of its first child at an angle (§12.5).
- **`<pattern type="" count="" [axis=z] [spacing=""] [angle=360]>`**
  copies its children (§12.6).

## 6. Composition

### 6.1 Imports

§3.4. An imported part is drawn by its alias.

### 6.2 Two kinds of instance

- A **bare instance**, without `at` and `port`, is drawn where it stands,
  moved by the groups around it. It may stand anywhere a solid may.
- A **mating instance**, with `at` and `port`, is placed by the compiler.
  It may stand only in an `<assembly>`, an error in every version
  elsewhere.

### 6.3 Mates

```xml
<assembly>
  <plate>
    <bolt at="hole" port="head" length="20"/>
  </plate>
</assembly>
```

`at` names a port of the parent, `port` one of the instance itself. The
parent stays where it is. The child is moved and turned until the two
ports are in one place, their normals point in opposite directions and
their `up` directions agree.

So a bolt whose `head` port has `normal="-z"` sits on a plate's `+z` port
without turning, and a part mated by a port with `normal="+z"` is turned
over. A port without `up` gets a derived one (§5.1), which suits round
parts.

Several children of one instance are placed independently. Outside an
assembly an instance holds nothing: a child there is an error.

### 6.4 Into a sub-assembly

An imported assembly keeps its own mates. Ports inside it are reached by
instance id, one dot for each level: `at="plate-bottom.top"` on a child
of `<bip>` is the port `top` of the instance `plate-bottom` in `bip`. The
same works in `port` and `<connect>`.

### 6.5 Mates across the tree

```xml
<assembly>
  <plate-bottom>
    <bolt id="b1" at="hole" port="thread-end"/>
  </plate-bottom>
  <plate-top id="pt" at="plate-bottom.top" port="bottom"/>
  <connect a="b1.shaft" b="pt.hole"/>
</assembly>
```

A mating instance at the top level, like `pt`, begins its `at` with the
id of the instance it mates to.

A `<connect>` between two instances that are not joined yet places the
second on the first. One between instances that are joined already is
checked, and it is an error when it disagrees with the other mates.
Instances that no mate joins to the rest stand at
the origin, with a warning that lists them.

An `at`, `port` or `<connect>` that names an instance or port that does
not exist, or mates an instance to itself, is an error in every version.

### 6.6 Loops

`<for>` and `<pattern>` are unrolled before mates are worked out.

### 6.7 Values on an instance

Every attribute of an instance other than `id`, `at` and `port` sets the
param of that name, of the imported file or the def:
`<bolt length="20"/>`. A name the target does not declare, and a value
outside its bounds, are errors in every version. Params worked out from
that param follow it.

## 7. Expressions

The full rules are in [Expressions](expressions.md).

### 7.1 Syntax

`{name}`, `{a + b * 2}`, `{max(a, b)}`, `{module.func(x)}`. A plain
number needs no braces. Functions: `sin`, `cos`, `tan` (of degrees),
`asin`, `acos`, `atan2(y, x)` (in degrees), `sqrt`, `abs`, `floor`,
`ceil`, `round`, `min(a, b)`, `max(a, b)`, `pow(a, b)`; constants `pi`
and `tau`.

### 7.2 Operators

`+ - * / %`, a sign, and parentheses. There is no `^`, no comparison and
no condition.

**A hyphen between letters or digits is part of a name**: `{w-2}` is the
name `w-2`. Subtract with spaces: `{w - 2}`. Other spaces inside braces
mean nothing.

### 7.3 Names

A name is a param of this file or of the def around it, the variable of a
loop around it, `pi` or `tau`. `name(...)` is a built-in function, else
one of the file's scripts; `module.name(...)` one of an imported module.

### 7.4 Axis aliases

`x`, `+x`, `-x` and the same for y and z stand for a unit vector, as the
whole value of a vector attribute or an `axis`. They are not accepted
inside a `transform`.

### 7.5 A sign before braces

`height="-{a}"` is the same as `height="{-a}"`.

## 8. Lua

### 8.1 The sandbox

Scripts have `math`, `string`, `table`, the harmless base functions, and

- `cadml.path(points)`: `{{x, y}, ...}` as closed path data;
- `cadml.param(name)`: the value of a param of this file.

There are no files, no clock and no loading of code. All scripts of one
compile share one budget of instructions and memory (§16), and going over
it is an error in every version. The same input gives the same output on
every run (§10.7). The full list and the limits are in
[Lua embedding](../lua-embedding.md).

### 8.2 Names

A script sees the file's param `max-thickness` as the variable
`max_thickness`. Lua's own names are written in expressions as they are:
`{airfoils.naca_4digit(chord, 12, 40)}`.

The code outside functions runs once for the file, and once more for each
set of values a def is used with, so a global that counts calls starts
again there.

### 8.3 Modules

`import "x.lua" as m` runs the file in its own environment. When it
returns a table, the functions in it are `m.name`; when it returns
nothing, its global functions are. Returning anything else is an error.

### 8.4 Inline scripts

A function of a `<script>` is called by its bare name from expressions of
the same file. It may call the modules the file imports, by alias.

### 8.5 What scripts see of each other

A module sees neither the inline scripts nor other modules, and cannot
change what they see. In a file older than 0.4 a bare name that a script
does not define is still looked up in the inline scripts and then in the
modules, with a warning.

## 9. Compilation

The compiler turns a `.cadml` and all it imports into one `.fcadml`
([compiler](../compiler.md) has the passes).

### 9.1 What the compiler works out

Imports, loops and patterns, mates (as transforms with literal numbers),
and every expression that calls a script function (as its value).

### 9.2 What stays as written

Expressions without a script call. The engine works them out from the
`<param>`s of the flat file, and needs no Lua.

### 9.3 Values that change a count

An instance may set a param that a loop, a pattern, a mate or a script
call depends on. The compiler then makes a copy of the def for those
values, which must be numbers it can work out. Instances with the same
values share a copy.

### 9.4 Changing compiled output

Changing a `<param>` in a flat file changes the expressions that read it,
not what the compiler worked out from it. Change the source, or give
`--param`, and compile again.

### 9.5 Every file is a namespace

The names a file writes (params, defs, imports, script functions) mean
what that file says they mean, and no other file can change them.

- Files may use the same names without a clash.
- An imported part is `<alias/>`, or `<alias.part/>` when its file
  exports several. Defs of an imported file are private to it.
- A file imported from several places is one set of definitions.
- A value crosses into another file only on an instance:
  `<bolt length="{length}"/>`. It is in the units of the imported file.
- A part from a file with other `units` is scaled to the units of the
  file that draws it.

A breach is an error in a file that declares 0.4. In an older file it is
a warning, and the name means what 0.3 took it to mean:

| Written in an older file | What it gives |
|---|---|
| Two imports with one alias | The later import |
| An import and a `<def>` with one name | The import |
| `<alias/>` for a file with several parts | Its last part |
| A `<def>`, import or param that only the entry file has | The entry file's |
| A script function of another file | That function |
| `<alias.def/>`, a private def | That def |
| A name defined nowhere, a script function that fails | Nothing is drawn for it |

In every version an imported file reads its own params, and a param
worked out from another follows a value passed on the instance. Where
that changes a size that 0.3 produced, the compiler says so and gives the
value to pass to keep the old one.

## 10. The flat format (`.fcadml`)

### 10.1 Structure

`cadmlc examples/bolt-on-plate/bolt-on-plate.cadml`, shortened:

```
# "..." stands for what is left out
version 0.4.0
compiled
description "..."

<sources>
  <source id="0" path="bolt-on-plate.cadml" hash="e17f60c1..."/>
  <source id="1" path="plate.cadml" hash="c32926e7..."/>
  <source id="2" path="bolt.cadml" hash="8698be8a..."/>
</sources>
<def name="plate" color="#506070" src="1:9:2">
  <param name="thick" value="6" src="1:6:1"/>
  <difference src="1:10:4"> ... </difference>
  <port name="hole" position="0 0 {thick}" normal="0 0 1" up="1 0 0" src="1:27:4"/>
</def>
<def name="bolt" color="#383838" src="2:10:2"> ... </def>
<part name="bolt-on-plate" src="0:8:2">
  <group id="plate" src="0:19:4"><plate src="0:19:4"/></group>
  <group id="bolt" transform="translate(0, 0, 6)" src="0:20:6"><bolt src="0:20:6"/></group>
</part>
```

| In the source | In the flat file |
|---|---|
| An imported part | A `<def>` with a unique name: `bolt`, `arm.bolt`; a private def is `bolt.head`; a name already taken gets `-2`, `-3`, … |
| An imported `.lua` file | A `<script>`, `cadml.module("alias", [[ ... ]])` |
| `param` lines | `<param>`s (§10.2.1) |
| `<for>`, `<pattern>` | One `<group iteration="k">` per copy |
| `<assembly>` | One `<part>` (§10.6) |
| An expression that calls a script | Its value, with 17 significant digits, or its text |
| `<stl src>`, `texture` | The file's bytes: `data`, `texture-data` |
| Instances with values that change a count (§9.3) | One copy of the def per set of values: `gear`, `gear-2` |
| A file with other `units` | A `<group transform="scale(...)">` around its instances |

`<sources>` comes first. The other elements follow in no fixed order.

### 10.2 The `compiled` line

The settings of §3.3 are the only frontmatter of a flat file; its
`version` is that of the entry file, in three numbers. The line
`compiled` after `version` marks it as output of the compiler. Only then

- `<sources>` and `src` are believed. In a hand-written file they are an
  error, and ignored in an older one;
- `<script>`s are kept as text and not run;
- names may have the forms the compiler makes, `bolt.head` and `bolt#2`;
- `import` and `param` lines are errors.

Output of the 0.3 compiler has no such line: a file older than 0.4 counts
as compiled when it has a `<sources>` table.

### 10.2.1 Params

The entry file's params become children of each of its parts, an imported
file's of each def made from it, in the order of the source. A default
that calls a script is written as its value.

### 10.3 Elements that are gone

`<assembly>`, `<connect>`, `<for>`, `<pattern>`, `at` and `port`.
`<cut>`, `<port>` and `<param>` stay.

### 10.4 `<sources>`

`id` counts from 0, the entry file, in the order the compiler finds the
files, depth first. `path` is relative to the entry file's folder, with
forward slashes; a tool looks for it from the folder of the `.fcadml`.
`hash` is the SHA-256 of the file, without a byte-order mark, in
lower-case hex: a tool that finds another hash on disk knows the
positions are out of date. `version` is written for a file that declares
another version than the document; its elements are judged by it.

Any file can say `compiled`, so paths, hashes and positions are claims of
whoever wrote it.

### 10.5 `src`

`src="<source id>:<line>:<column>"`, line and column from 1, is where the
element was written. An element the compiler made has the position of the
one that caused it (§11). An id that is not in the table is an error.

### 10.6 Assemblies

Each instance becomes `<group id transform>` around the instance, a
sub-assembly a group of such groups. The id is the one written, else the
element's name; where that is taken, also by an id written further down,
`#2`, `#3`, … is added. Other groups have an `id`
only where the author wrote one.

### 10.7 Idempotence

Compiling a flat file again gives the same bytes, and so does compiling
the same sources again with the same build. Builds for different platforms
may differ in the last digits of what scripts compute (`math.sin`, `^`)
and of numbers in a `transform`.

### 10.8 Without sources

`cadmlc --strip-sources` leaves out `<sources>` and `src`. Diagnostics
then give positions in the flat file. The versions of the files are left
out too: the whole output is read by the entry file's version, so a
warning of an older import can become an error. When files older than
0.4 are mixed with files of 0.4, `cadmlc` warns; keep the sources then.

### 10.9 What a flat file does not keep

It builds the same solids. It does not hold loops, mates or imports to
change, the names of mesh and image files, comments, warnings of the
compile, or which parts were assemblies: `cadmlcheck` compares instances
only in a `.cadml`. `--param` finds no param to set in it.

## 11. Positions of generated elements

| Made by | Has the position of |
|---|---|
| A mate | The instance with `at` and `port`, or the `<connect>` |
| A copy of a loop or pattern | The `<for>` or `<pattern>`; the elements in it keep their own |

## 12. Modifiers

`<fillet>`, `<chamfer>` and `<shell>` each take one child of a narrow
class. Anything else is an error; in an older file a fillet or chamfer
then does nothing and a shell gives nothing.

### 12.1 What `<fillet>` and `<chamfer>` accept

A solid that is

- **convex**: no inside corner anywhere, whether or not `select` chooses
  it. An L-shaped profile, a block with a hole and a union of two blocks
  all fail, and the message gives the corner's end points; and
- **flat at the selected edges**: an edge of a curved face, such as the
  rim of a cylinder or the corner of a `<rect rx>`, fails. A face counts
  as curved where it bends by 30 degrees or less from one flat piece to
  the next, so a prism of 12 or more sides can be rounded along its
  length but not around its ends.

A block is the typical input. A `<group transform>`, `<intersect>` or
`<hull>` with such a result is accepted, and the faces at an edge may
meet at any angle. Separate pieces are worked on one by one.

### 12.2 `<fillet>`

Each selected edge is replaced by part of a cylinder of `radius` that
touches both faces, with the facets of the curve accuracy (§5.2). Where
edges meet, the corner is where their rounds cross, not part of a sphere.

The round touches each face `radius / tan(a / 2)` from the edge, `a`
being the angle between the faces; at a right angle that is `radius`. The
strips so taken from a face may meet but not cross, and may not reach
past it. On a block, a radius of half the shortest side is the largest.

### 12.3 `<chamfer>`

Each selected edge is replaced by a flat face that meets both faces
`distance` from the edge. Where three such edges meet, the new faces meet
in a point. The limit is that of a fillet's strips.

### 12.4 `<shell>`

The child is an `<extrude>`, written directly inside, of one convex
outline: a circle, a rect with or without `rx`, a convex path. The
outline is moved inwards by `thickness`, and walls and caps are that
thick. A thickness that leaves no inside is an error: half the outline's
width or more, or caps that together fill the height.

`open` takes caps away. The shell stands where its `<extrude>` does: the
start cap is at `z = 0` and the end cap at `z = height`, or at
`-height/2` and `height/2` with `symmetric="true"`.

| `open` | Takes away |
|---|---|
| absent | nothing: a closed hollow body |
| `start`, `end` | that cap |
| `start end` | both: a tube |
| `face:position.z=0` | the cap at that height |
| `face:normal=+z` | **both**: a normal matches either way round (§13.3) |

A selector that matches neither cap is an error. A side wall cannot be
opened.

### 12.5 `<cut>`

Cuts one end of its first child with a tilted plane.

| Attribute | Meaning |
|---|---|
| `face` | `start` or `end`: the child's lowest or highest end along z |
| `type` | `miter`: tilted along x by `angle`. `bevel`: along y by `angle`. `compound`: turned about y by `miter`, then about x by `bevel`. Absent: the other children are the cutter, and there must be one |

The plane passes through the edge that stays, not through the middle of
the end, so the stock keeps its full length there. A positive angle keeps
the edge at the lowest x (for a bevel, y), a negative one the edge at the
highest.

Angles lie between -90 and 90 degrees, both excluded. A cut that runs out
of the far end of the stock is reported.

### 12.6 `<pattern>`

| `type` | Copy `i`, from 0 to `count - 1` |
|---|---|
| `linear` | moved by `i × spacing` along `axis`; `spacing` is required, `angle` is not read |
| `circular` | turned by `i × angle / count` about `axis` through the origin; `spacing` is not read |

`count` is a whole number from 1 to 10 000 and includes the copy that is
not moved. `axis` is an alias or a vector, of which only the direction
counts. In an older file a linear pattern also multiplies by its length,
with a warning. An axis of length 0 is an error in every version.

A pattern is unrolled by the compiler, like a loop.

## 13. Selectors

`select` on `<fillet>` and `<chamfer>` chooses edges, `open` on `<shell>`
faces.

### 13.1 Grammar

```
selector   ::= "all" | scope ":" field comparator value
scope      ::= "edge" | "face"
comparator ::= "=" | ">" | "<" | ">=" | "<="
value      ::= number | axis alias | vector
```

Spaces around the comparator are allowed. A selector is one condition;
there is no `and`, `or` or `not`. To treat groups of edges differently,
split the shape. A `<chamfer>` may hold another `<chamfer>`; a
`<fillet>` leaves curved faces, so nothing can follow it.

### 13.2 Edges

| Field | Example |
|---|---|
| `along`, only with `=` | `edge:along=z` |
| `position.x`, `.y`, `.z`, of the edge's midpoint | `edge:position.z=20` |
| `length` | `edge:length>10` |
| `dihedral`, the angle inside the solid, in degrees: 90 on a block | `edge:dihedral>100` |

`along` matches either direction, within 1 degree. Numbers are equal
when they differ by less than a millionth of the larger one, or by less
than 1e-9.

### 13.3 Faces

| Field | Example |
|---|---|
| `normal`, only with `=` | `face:normal=+z` |
| `position.x`, `.y`, `.z`, of the middle of its corners | `face:position.z=10` |
| `area` | `face:area>100` |

`normal` matches either direction, within 1 degree: `+z` is top and
bottom. Use `position` to tell them apart.

### 13.4 Errors

A selector that cannot be read, or an edge selector where a face is
needed, is an error in every version. One that matches nothing, or an
edge the modifier cannot work on (§12.1), is an error; it never falls
back to all.

## 14. Diagnostics

### 14.1 Categories

| Category | About |
|---|---|
| `parse` | XML or frontmatter that cannot be read |
| `schema` | Attributes, elements in the wrong place, expressions that cannot be read |
| `vocabulary` | Names of elements, defs and params |
| `import` | Files |
| `validation` | `min`, `max` and values passed to params |
| `composition` | Mates, loops and patterns |
| `lua` | Scripts |
| `internal` | A mistake in the compiler; please report it |
| `engine` | Geometry that cannot be built as written |
| `solid`, `interference`, `gap` | `cadmlcheck` on the finished parts |

### 14.2 Errors and warnings

**Geometry that cannot be built as written is an error**, and the tools
write nothing for a document with an error.

A few findings are warnings in every version, because the solid is the
one described and probably not the one meant:

- a profile drawn clockwise, which is turned round;
- a setting below an import or a param;
- an `<stl>` mesh that is not closed or holds a triangle twice;
- instances that no mate joins (§6.5);
- a part in several loose pieces, or with a sheet of no thickness in it
  (`cadmlcheck`);
- a `texture-scale` that is not positive.

### 14.3 Format

The tools print one diagnostic per line on stderr:

```
plate.cadml:12:6: error[engine]: extrude: `height="0"` must be a number greater than 0
```

The path is the file the mistake is in, which may be an imported one. A
diagnostic about the document as a whole has no position. After 200
diagnostics only their number is given.

Exit codes: 0 nothing wrong, 1 the design has errors, 2 the tool was used
wrongly.

## 15. Versions

### 15.1 Numbers

`major.minor`; a third number is accepted and ignored. A minor version
adds elements, attributes and checks, and older files keep compiling. A
major one may break them.

### 15.2 Each file by its own version

A file is read by the rules of the version it declares: its reserved
names, its attributes, and whether a finding is an error or a warning. An
older file imported into a 0.4 document keeps its warnings.

A document may import files of its own version or older, not newer. A def
whose name the entry file's version reserves (`stl` in a `version 0.1`
file) cannot be imported; rename it.

### 15.3 History

| Version | Adds |
|---|---|
| 0.1 | The language |
| 0.2 | `<stl>` |
| 0.3 | `texture` and its companions on `<part>` and `<def>` |
| 0.4 | No element and no attribute. Strict checks, every file a namespace (§9.5), one curve accuracy in millimetres (§5.2), STL in millimetres, scaling between units |

Any other version is an error.

### 15.4 The version rule

**What 0.4 reports as an error is a warning, with the same text, in a
file that declares an older version**, and the file builds what it built
before. Three kinds of thing do not follow the declared version.

**Errors in every version**: XML or frontmatter that cannot be read; a
missing, cyclic or outside file; an image or mesh that is not one; a
file with nothing to build; a reserved name; two defs or two exports of
one name; a value passed to a param that does not exist or does not
allow it; a loop or pattern without a count that can be worked out; a
pattern about an axis of length 0; a mate that names nothing; a script
that cannot be read; a selector that cannot be read; division by zero;
the limits of §16.

**Corrected geometry**: mates turn the child, sub-paths make holes, an
imported file reads its own params, a param worked out from another
follows it. [Upgrading](../upgrading-to-0.4.md) lists all of them.

**Changed defaults**, which go by the version of the entry file:

| | Before 0.4 | From 0.4 |
|---|---|---|
| Curve accuracy (§5.2) | Document units or fixed steps | 0.005 mm |
| STL export | In document units | In millimetres |
| A part from a file with other `units` | Not scaled, with a warning | Scaled |

## 16. Limits

Going over any of these is an error in every version.

| What | Limit |
|---|---|
| One source file | 64 MiB |
| Files imported by one document | 1 000, and 256 MiB together |
| One texture image | 16 MiB |
| Elements inside each other, as written and as built through defs | 256 |
| Brackets, calls and signs inside each other in an expression | 256 |
| Instances inside instances | 64 |
| Values of one `<for>`, counted or listed | 100 000 |
| `count` of one `<pattern>` | 10 000 |
| Attribute text in all copies made by loops and patterns | 64 MiB |
| Copies of defs for passed values (§9.3) | 4096 |
| `segments` | 4096 |
| `turns` of a `<helix>` | 10 000 |
| Points of one `<path>`, curves cut into pieces | 30 000 |
| Triangles of one `<stl>` | 1 000 000 |
| Triangles of all solids built | 2 000 000 |
| Solids joined where they overlap, or given to other booleans and hulls, in all | 10 000 |
| Size of a coordinate | 1e12 |
| Lua, all scripts of one compile | 100 000 000 instructions, 64 MiB held at once, 1 GiB in total |

A solid counts once, when it is made, for each copy that is built. The
result of a boolean, a hull, or of joining children that overlap is a
new solid. Groups, instances and parts around a solid add nothing.

A program that embeds the engine may set the limits on triangles, solids,
path points and depth itself, and may stop an evaluation between two
elements. One boolean of very many facets is not cut short, so files from
strangers belong in a process that can be stopped from outside.
