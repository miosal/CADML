# Writing CADML

The one page to read before writing a part, for people and programs. It
describes `version 0.4`. Beyond it: worked patterns in the
[cookbook](cookbook.md), the tools in [Check a part](check-a-part.md),
the full rules in [`spec/language.md`](spec/language.md).

Samples that start with a `version` line compile as printed.

## 1. A file

```
version 0.4
units mm
description "Wall bracket: a base with two holes and an upright with one cross hole."

param base-w = 60
param base-d = 40
param t      = 5            # thickness of base and upright
param up-h   = 30           # height of the upright above the base
param hole-d = 4.5
param over   = 1            # how far a cutter reaches past the surface

<def name="hole">
  <param name="len" value="5"/>
  <group transform="translate(0, 0, {-over})">
    <extrude height="{len + 2 * over}"><circle r="{hole-d / 2}"/></extrude>
  </group>
</def>

<part name="bracket" color="#607080">
  <difference>
    <union>
      <!-- base: centred on the origin, bottom at z = 0 -->
      <extrude height="{t}">
        <rect x="{-base-w / 2}" y="{-base-d / 2}" width="{base-w}" height="{base-d}" rx="4"/>
      </extrude>
      <!-- upright along the back edge; it starts at z = 0, inside the base -->
      <group transform="translate({-base-w / 2}, {base-d / 2 - t}, 0)">
        <extrude height="{t + up-h}"><rect width="{base-w}" height="{t}"/></extrude>
      </group>
    </union>

    <!-- two holes down through the base -->
    <for var="x" values="-20 20">
      <group transform="translate({x}, -5, 0)"><hole len="{t}"/></group>
    </for>

    <!-- one hole along +y through the upright: rotate(-90, 1, 0, 0) lays +z along +y -->
    <group transform="translate(0, {base-d / 2 - t}, {t + up-h / 2}) rotate(-90, 1, 0, 0)">
      <hole len="{t}"/>
    </group>
  </difference>
</part>
```

1. **Frontmatter**, one statement per line, in this order: `version`;
   other settings (`units`: `mm`, `cm`, `m`, `in` or `ft`;
   `description`); `import` lines; `param` lines. Comments start with
   `#`. It ends at the first `<`, so an XML comment above a `param` line
   cuts it short.
2. **Body**: `<def>`s and `<script>`s, then one or more `<part>`s (or an
   `<assembly>`). There is no root element.

## 2. The elements

There are no others: no `<box>`, `<cylinder>`, `<sphere>`,
`<translate>`, `<use>` or `<if>`. An unknown element or attribute is an
error, and so is an element in a place where it is not read, such as a
`<circle>` directly in a `<part>`.

| Element | Attributes (`*` required) | Holds / makes |
|---|---|---|
| `<part>` | `name`, `color` (`#rrggbb` or a basic colour name), `texture`, `texture-scale` | One named solid. Its children are joined. |
| `<def>` | `name`*, `color` | A reusable solid, used as `<name/>`. `<param name value [min] [max]/>` children are its params: `<name len="8"/>`. |
| `<group>` | `transform`, `color` | Moves its children (§3, rule 5). |
| `<rect>` | `width`*, `height`*, `x`, `y`, `rx`, `ry` | 2D. `(x, y)` is the lower left corner; default 0, 0. |
| `<circle>` | `r`*, `cx`, `cy`, `segments` | 2D. `segments="6"` makes a hexagon. |
| `<path>` | `d`* | 2D, SVG path data (`M L H V C S Q T A Z` and lower case). Inner outlines are holes. |
| `<extrude>` | `height`*, `symmetric` | One 2D child, extruded along +z from z = 0. |
| `<revolve>` | `axis`* (`x` `y` `z`), `angle`, `segments` | One 2D child, turned about the axis (rule 7): cones, spheres, rings. |
| `<sweep>` | | One 2D child and one `<helix>`: threads, springs. In the profile, x points away from the axis and y along it, with 0, 0 on the helix. |
| `<helix>` | `radius`*, `pitch`*, `turns`*, `taper`, `direction` | The curve of a `<sweep>`: from `(radius, 0, 0)` up +z. `direction` is `ccw` (default, a right-hand thread) or `cw`; `taper` is the change of radius per turn. |
| `<loft>` | | Two or more `<sketch>`es, joined in order. All need the same number of points. |
| `<sketch>` | `plane` (`xy` `xz` `yz`), `origin`, `rotation`, `normal` | One 2D child, placed in space. Only inside `<loft>`. |
| `<union>` `<intersect>` `<hull>` | | Join, common volume, convex hull of the children. |
| `<difference>` | | First child minus the others. |
| `<fillet>` | `radius`*, `select` | Rounds the edges of one convex, flat-faced child (rule 9): all, or those of `select="edge:along=z"`, `select="edge:position.z=20"`. |
| `<chamfer>` | `distance`*, `select` | Bevels them at 45 degrees, chosen the same way. |
| `<shell>` | `thickness`*, `open` (`start`, `end`, `start end`) | Hollows one `<extrude>` of a convex outline. The wall grows inwards; `start` is the bottom, `end` the top. |
| `<cut>` | `face`* (`start` `end`), `type` (`miter` `bevel` `compound`), `angle`, `miter`, `bevel` | Cuts the end of its first child at an angle. |
| `<pattern>` | `type`* (`linear` `circular`), `count`*, `axis`, `spacing`, `angle` | Copies its children: `spacing` apart along `axis`, or turned about it and spread over `angle` (360). |
| `<for>` | `var`*, and `values` or `from` `to` `steps` | Repeats its children with `{var}` set (rule 11). |
| `<stl>` | `src`* | A mesh file as a solid, its numbers read in the file's `units`. |
| `<svg>` | | Flips y for path data pasted from an SVG file. |
| `<script>` | `lang="lua"` | Lua functions, called as `{name(args)}`. |
| `<port>` | `name`*, `position`*, `normal`*, `up` | A mating point on a part or def, for assemblies. Written out one by one: not inside a `<for>`. |
| `<assembly>`, `<connect>` | | Instances placed by their ports (end of §3; [cookbook](cookbook.md#assemblies)). |

Expressions go in braces: `{a + b * 2}`, `{-w / 2}`. Operators
`+ - * / %` and parentheses. Functions: `sin cos tan` (degrees),
`asin acos atan2` (give degrees), `sqrt abs floor ceil round`,
`min(a, b)`, `max(a, b)`, `pow(a, b)`; constants `pi`, `tau`.

A countersunk screw hole is a cylinder and a cone; a `<revolve>` makes
the cone, here drawn as (radius, height). For a counterbore, use a wider
cylinder in its place.

```
version 0.4
param t      = 6
param hole-d = 4.5
param head-d = 9
param over   = 1

<def name="screw-hole">
  <group transform="translate(0, 0, {-over})">
    <extrude height="{t + 2 * over}"><circle r="{hole-d / 2}"/></extrude>
  </group>
  <!-- 90 degree cone: radius head-d / 2 at the top face, z = t -->
  <revolve axis="z">
    <path d="M 0,{t - head-d / 2} L {head-d / 2 + over},{t + over} 0,{t + over} Z"/>
  </revolve>
</def>

<part name="plate">
  <difference>
    <extrude height="{t}"><rect x="-20" y="-10" width="40" height="20"/></extrude>
    <for var="x" values="-12 12">
      <group transform="translate({x}, 0, 0)"><screw-hole/></group>
    </for>
  </difference>
</part>
```

## 3. Rules that trip people up

1. **Names are kebab-case**: `hole-d`, never `hole_d` or `holeD`. That
   goes for params, defs, parts, ports, ids and loop variables. Lua
   functions keep their Lua names: `{tooth_r(3)}`.
2. **A hyphen between letters or digits is part of a name.** `{w-2}` is
   the name `w-2`. Subtract with spaces: `{w - 2}`.
3. **No `^`, no comparisons, no conditions.** Write `pow(a, b)`, `min`,
   `max`; anything else is a Lua function.
4. **A number is one number**: `10`, not `10mm`, and one `{...}`, not
   `{a}{b}` or `{a}5`. Lengths are in the file's `units`; angles are
   degrees.
5. **Transforms are 3D and exact**: `translate(x, y, z)`,
   `rotate(deg, ax, ay, az)`, `scale(sx, sy, sz)`, `mirror(nx, ny, nz)`.
   `rotate(90)`, `translate(1, 2)` and `rotate(90, x)` are errors. A
   param needs braces: `translate({x}, 0, 0)`. In a chain the
   **rightmost** operation is applied first.
6. **`<extrude>` goes along +z only.** To lay a solid along another
   axis, turn it: `rotate(90, 0, 1, 0)` takes +z to +x,
   `rotate(-90, 1, 0, 0)` takes +z to +y. `<rect>` is not centred:
   write `x="{-w / 2}" y="{-d / 2}"`.
7. **A `<revolve>` profile is (radius, height)** for `axis="z"` and
   `axis="y"`: x is the distance from the axis and must not be
   negative. For `axis="x"`, x runs along the axis and y is the radius.
   The profile goes directly inside, without a `<sketch>`.
8. **Solids that should be one piece must overlap.** If they only touch,
   rounding decides whether they join, stay apart or keep a sheet of no
   thickness between them. Start a boss inside the body it stands on.
   **Cutters reach past** the surface they cut through (`over` in the
   samples), so that no skin is left.
9. **Fillet, chamfer and shell work on simple blocks only**: a convex
   solid with flat faces, typically an `<extrude>` of a `<rect>`. No
   holes, inside corners or curved faces. Apply them to each piece
   first, then join and cut. For corners rounded in plan, `<rect rx>` is
   simpler. `<shell>` takes an `<extrude>` directly.
10. **Draw outlines counter-clockwise** (x to the right, y up) and end
    them with `Z`. A hole is a second outline inside the first:
    `M 0,0 L 10,0 10,10 0,10 Z M 3,3 L 7,3 7,7 3,7 Z`. Outlines must
    not cross. In an arc, sweep flag `1` turns counter-clockwise.
11. **`steps` on `<for>` is how many values**, not the step:
    `from="0" to="20" steps="3"` gives 0, 10, 20. In `values`, each
    value is a number, a name or an expression in braces:
    `values="0 {w / 2} {w}"`. A loop variable must not have the name of
    a param.
12. **A circular `<pattern>` turns about the origin**: move the child
    out to its radius inside the pattern.
13. **A file sees only its own names.** `import "bolt.cadml"` gives
    `<bolt/>`, which reads its own params; pass values on the instance:
    `<bolt length="20"/>`. Every imported file lies in the entry file's
    folder or below it.
14. **Lua**: `<` and `>` in a `<script>` need `<![CDATA[ ... ]]>`. With
    `import "gear.lua" as gear`, call `{gear.outline(n)}`. A function
    returns a number, or path data: `cadml.path({{x, y}, ...})` makes it
    from points. Lua's `math.sin` takes radians; the expression `sin`
    takes degrees. Param `hub-r` is `hub_r` in a script.
15. **An `<assembly>` becomes one part.** For bodies with their own
    colour or their own STL, write several `<part>`s in one file, placed
    with `<group transform>`.

In an assembly, `at` names a port of another instance and `port` one of
the instance itself. The compiler moves and turns the instance until the
two points meet, the `normal`s face each other and the `up`s agree. To
turn an instance about its port, such as a gear by part of a tooth, turn
the `up`: `up="{cos(a)} {sin(a)} 0"`.

```
version 0.4

<def name="plate">
  <extrude height="6"><rect x="-20" y="-20" width="40" height="40"/></extrude>
  <port name="seat-1" position="-10 0 6" normal="+z" up="+x"/>
  <port name="seat-2" position="10 0 6" normal="+z" up="+x"/>
</def>

<def name="pin">
  <extrude height="15"><circle r="3"/></extrude>
  <port name="foot" position="0 0 0" normal="-z" up="+x"/>
</def>

<assembly name="stand">
  <plate id="base"/>
  <for var="i" values="1 2">
    <pin id="pin-{i}" at="base.seat-{i}" port="foot"/>
  </for>
</assembly>
```

## 4. Check what was built

A file that compiles is not yet the part that was meant. After every
edit:

```
cadmlcheck bracket.cadml             compiles, closed solid, one piece, no overlaps
cadmlbounds bracket.cadml            overall size (the line `size`)
cadmlmass bracket.cadml              volume
cadmlholes bracket.cadml             every round hole: diameter, depth, through or blind
cadmlsection bracket.cadml --plane xz --at 17.5 --text      a cut, as numbers
```

1. **`cadmlcheck`** must print `OK - 0 error(s), 0 warning(s)` and exit
   0. Each finding is one line, `file:line:column: error[...]: message`,
   and says what to write. Fix the first and run again.
2. **Compare numbers with what you expect.** Work out the size and a
   rough volume by hand first. For the bracket above:

   ```
   size 60.000 x 40.000 x 35.000 mm
   volume         20727.58 mm^3
   part       dia (mm)  depth (mm)  kind     axis   mouth at
   bracket       4.500       5.000  through  z      -20.000, -5.000, 5.000
   bracket       4.500       5.000  through  y      0.000, 20.000, 20.000
   bracket       4.500       5.000  through  z      20.000, -5.000, 5.000
   ```

   A cutter that misses is not an error: the volume and the hole list
   are what show it. `cadmlmass` answers in mm³ and mm in every unit,
   the other tools in the file's `units`.
3. **Cut it** where the detail is. `--plane xz --at 17.5` cuts at
   y = 17.5 and lists each outline with its bounds; a hole that should
   be there is a line that says `hole`:

   ```
   part `bracket` at y = 17.5: 2 outline(s), area 2084.141 mm^2
     outer  x -30.000 to 30.000  z 0.000 to 35.000  area 2100.000  4 points
     hole   x -2.250 to 2.250  z 17.750 to 22.250  area 15.859  48 points
   ```

   Without `--text` the same command writes an SVG to look at.
4. **Look**: `cadmlstl bracket.cadml -o bracket.stl` writes the mesh, in
   millimetres.

More: `--param name=value` on any tool tries another value without
editing the file; `cadmldiff a.cadml b.cadml` says what an edit changed;
`cadmlwalls` finds the thinnest wall; `cadmlcheck --min-gap 0.2` checks
the clearance between parts that do not touch. For a pair that touches
somewhere, such as a lid on its box, measure the fit in a section.

## 5. What the common messages mean

| Message | Do |
|---|---|
| `` `w-2` is read as one name `` | Spaces around the minus. |
| `<rect> has no attribute ...` | Use one of the attributes listed. |
| `extrude: has no <rect>, <circle> or <path> to build from` | Put the 2D element directly inside, without a `<sketch>`, `<def>` or `<for>` around it. |
| `part ... is empty` | A size is 0, or a cutter removed everything. |
| `part ... is in N loose pieces` | Make the pieces overlap (rule 8). |
| `fillet: the shape has an inside corner` / `borders a curved face` | Fillet the plain block, then join and cut (rule 9). |
| `... is too large for this shape` | At most half the shortest side. |
| `revolve: the profile crosses the axis` | Keep every radius at 0 or more (rule 7). |
| `path: an outline crosses itself or another outline` | Split it into shapes and `<union>` them. |
| `profile polygon is wound clockwise` | Reverse the points, or wrap pasted SVG data in `<svg>`. |
| `` `name` is not defined in this file `` | Declare the param in this file, or pass it on the instance (rule 13). |
| ``Lua call `f`: script:3: ...`` | The error Lua gave, with the line of the script. |
