# CADML cookbook

Worked patterns for `version 0.4`. Read
[Writing CADML](writing-cadml.md) first: it has the file, the elements,
the rules and the check loop, and they are not repeated here.

A sample that starts with a `version` line (or a `# file:` line that
names it) is a whole file and compiles as printed. The others are
fragments.

- [Turned parts](#turned-parts)
- [Threads](#threads)
- [Patterns and loops](#patterns-and-loops)
- [Convex transitions](#convex-transitions)
- [Fillet, chamfer, shell](#fillet-chamfer-shell)
- [Curves from Lua](#curves-from-lua)
- [Assemblies](#assemblies)
- [Paths from an SVG file](#paths-from-an-svg-file)
- [Textures](#textures)

## Turned parts

```
version 0.4
param bore-d = 8
param od     = 18
param t      = 2

<part name="washer">
  <revolve axis="z">
    <path d="M {bore-d / 2},0 L {od / 2},0 {od / 2},{t} {bore-d / 2},{t} Z"/>
  </revolve>
</part>

<part name="ball">
  <group transform="translate(30, 0, 5)">
    <revolve axis="z"><path d="M 0,-5 A 5 5 0 0 1 0,5 Z"/></revolve>
  </group>
</part>
```

A path may touch the axis, as the ball's does, but not cross it. For
part of a turn, add `angle="180"`. A bell or hub curve comes from Lua:
`examples/compressor`.

## Threads

Sweep a triangle along a helix. In the profile, x is the distance
outwards from the helix and y runs along the axis: here the point is
`tri-h` deep in the shank, and the open side is one pitch tall, so that
neighbouring turns meet in a sharp crest.

```
version 0.4
param thread-d = 10
param pitch    = 1.25
param shank-l  = 40
param tri-h    = {0.866 * pitch}    # height of a 60 degree triangle
param over     = 0.1                # the cutter starts outside the shank

<part name="threaded-shank">
  <difference>
    <extrude height="{shank-l}"><circle r="{thread-d / 2}"/></extrude>
    <sweep>
      <helix radius="{thread-d / 2}" pitch="{pitch}" turns="{(shank-l - 1) / pitch}"/>
      <path d="M {-tri-h},0 L {over},{-pitch / 2} {over},{pitch / 2} Z"/>
    </sweep>
  </difference>
</part>
```

- An inside thread is the same with the triangle pointing outwards:
  `examples/hex-nut`.
- A thread that stands on a neck or in a cap is the ridge itself, swept
  and joined; let its foot reach into the wall.
- Every helix starts at angle 0, on +x, so a ridge on a neck and a ridge
  in its cap pass each other when one starts half a pitch higher.
- The turns must not run into each other: apart from a point that
  touches, as above, keep the profile shorter than `pitch`.

## Patterns and loops

```
version 0.4
param t      = 6
param hole-r = 3

<part name="flange">
  <difference>
    <extrude height="{t}"><circle r="50"/></extrude>
    <!-- bolt circle: 6 holes at radius 30 -->
    <pattern type="circular" count="6">
      <group transform="translate(30, 0, -1)">
        <extrude height="{t + 2}"><circle r="{hole-r}"/></extrude>
      </group>
    </pattern>
  </difference>
</part>

<part name="ribs">
  <group transform="translate(80, 0, 0)">
    <extrude height="2"><rect width="40" height="60"/></extrude>
    <!-- 5 ribs, 12 apart along +y; they start inside the base -->
    <pattern type="linear" count="5" axis="y" spacing="12">
      <extrude height="10"><rect y="5" width="40" height="2"/></extrude>
    </pattern>
  </group>
</part>

<part name="steps">
  <group transform="translate(0, 80, 0)">
    <!-- i = 0, 1, 2, 3; each disc reaches 1 into the one below -->
    <for var="i" from="0" to="3" steps="4">
      <group transform="translate(0, 0, {i * 5 - min(i, 1)})">
        <extrude height="{5 + min(i, 1)}"><circle r="{20 - 4 * i}"/></extrude>
      </group>
    </for>
  </group>
</part>
```

`count` includes the copy that is not moved. A circular pattern spreads
its copies over `angle` (360 by default) without filling its end: with
`angle="90" count="3"` they stand at 0, 30 and 60 degrees. The axis is z
unless `axis` says otherwise.

Use `<for>` when the copies differ or their places are a list:
`values="-20 0 35"`, `values="0 {w / 2}"`. Loops may be nested.

## Convex transitions

`<hull>` around two thin solids is the easy way to a tapered foot, a
funnel or a capsule:

```
version 0.4

<part name="round-to-square">
  <hull>
    <extrude height="1"><circle r="20"/></extrude>
    <group transform="translate(0, 0, 29)">
      <extrude height="1"><rect x="-8" y="-8" width="16" height="16"/></extrude>
    </group>
  </hull>
</part>
```

For sections that are not convex, or several of them, use `<loft>`:
`examples/propeller`.

## Fillet, chamfer, shell

Each takes a simple block, so apply it before joining or cutting.

```
version 0.4

<part name="rounded-plate">
  <difference>
    <fillet radius="2" select="edge:position.z=20">
      <extrude height="20"><rect width="60" height="30"/></extrude>
    </fillet>
    <group transform="translate(30, 15, -1)">
      <extrude height="22"><circle r="5"/></extrude>
    </group>
  </difference>
</part>

<part name="cup">
  <group transform="translate(90, 15, 0)">
    <shell thickness="2" open="end">
      <extrude height="30"><circle r="20"/></extrude>
    </shell>
  </group>
</part>
```

Without `select` every edge is worked on. `edge:along=z` is the upright
ones, `edge:position.z=20` those of the top face
([language.md §13](spec/language.md#13-selectors)). `open="end"`
removes the top cap of a shell, `open="start"` the bottom one.

## Curves from Lua

When a shape needs a formula, compute the points in Lua and give them to
a `<path>`.

```lua
-- file: naca.lua
-- Symmetric NACA 4-digit section as path data, nose at the origin.
function naca_4(thickness_pct, chord, n)
  local t = thickness_pct / 100
  local function half(i)                 -- x and half thickness at station i
    local xc = i / n
    return xc * chord, 5 * t * chord * (
        0.2969 * math.sqrt(xc) - 0.1260 * xc - 0.3516 * xc^2
      + 0.2843 * xc^3 - 0.1036 * xc^4)
  end
  local pts = {}
  for i = 0, n do                        -- lower surface, nose to tail
    local x, y = half(i)
    pts[#pts + 1] = { x, -y }
  end
  for i = n - 1, 1, -1 do                -- upper surface, back to the nose
    local x, y = half(i)
    pts[#pts + 1] = { x, y }
  end
  return cadml.path(pts)                 -- "M x,y L ... Z", counter-clockwise
end
```

The part that uses it:

```
# file: wing.cadml
version 0.4
units mm
description "Straight wing: an extruded NACA 0012 section."

import "naca.lua" as naca       # exposes naca.naca_4(...)

param chord     = 100
param span      = 250
param thickness = 12             # percent

<part name="wing">
  <extrude height="{span}">
    <path d="{naca.naca_4(thickness, chord, 40)}"/>
  </extrude>
</part>
```

A small function can stand in the file itself, in a
`<script lang="lua"><![CDATA[ ... ]]></script>`, and is then called
without a prefix. What Lua may use, and its limits, are in
[Lua embedding](lua-embedding.md).

## Assemblies

Parts from different files are placed by their `<port>`s: a point on the
part, a `normal` out of it, and an `up` that fixes the turn.

```
# file: motor.cadml
version 0.4
units mm

param body-l  = 50
param body-r  = 20
param shaft-l = 12
param shaft-r = 4

<part name="motor" color="#404040">
  <extrude height="{body-l + shaft-l}"><circle r="{shaft-r}"/></extrude>
  <extrude height="{body-l}"><circle r="{body-r}"/></extrude>
  <!-- on the end face of the body, pointing out of it -->
  <port name="shaft-out" position="0 0 {body-l}" normal="+z" up="+x"/>
</part>
```

```
# file: pinion.cadml
version 0.4
units mm

param bore-r = 4
param width  = 8

<part name="pinion" color="#c0a040">
  <difference>
    <extrude height="{width}"><circle r="12" segments="16"/></extrude>
    <group transform="translate(0, 0, -1)">
      <extrude height="{width + 2}"><circle r="{bore-r}"/></extrude>
    </group>
  </difference>
  <!-- on the bottom face, pointing out of it (down) -->
  <port name="bore" position="0 0 0" normal="-z" up="+x"/>
</part>
```

```
# file: drivetrain.cadml
version 0.4
units mm

import "motor.cadml"
import "pinion.cadml"

<assembly name="drivetrain">
  <motor id="m1">
    <pinion id="g1" at="shaft-out" port="bore"/>
  </motor>
</assembly>
```

The pinion is the child of the motor it mates to: `at` names the motor's
port, `port` its own. The compiler moves and turns the pinion until the
two ports are in one place, their normals point at each other and their
`up` directions agree.

- Give every port of a part that is not round an `up`. Without one, a
  direction is derived.
- A mating instance that is not nested names the instance it mates to:
  `<pinion at="m1.shaft-out" port="bore"/>` beside `<motor id="m1"/>`.
- Instances may stand in a loop. Four bolts in ports `hole-1` to
  `hole-4` of a plate:

  ```xml
  <plate id="plate"/>
  <for var="i" from="1" to="4" steps="4">
    <bolt id="bolt-{i}" at="plate.hole-{i}" port="head"/>
  </for>
  ```

  Arithmetic works there too when it gives a whole number:
  `at="link-{i - 1}.end"` builds a chain.
- `cadmlcheck` compares the instances with each other. For a pair that
  is meant to overlap (a press fit, a screw in a plate) add
  `<connect a="m1.shaft-out" b="g1.bore" allow-interference="true"/>`.
- An instance without `at` and `port` stands at the origin, or where a
  `<group transform>` puts it.
- The assembly compiles to one part. For bodies with their own colours
  or meshes, write several `<part>`s and place them with transforms:
  `examples/caster-wheel`.

## Paths from an SVG file

SVG's y axis points down. Inside `<svg>` it is flipped, so path data
copied from a drawing program comes out the right way up:

```
version 0.4

<part name="badge">
  <svg>
    <extrude height="4"><path d="M 20,15 L 80,15 80,45 20,45 Z"/></extrude>
  </svg>
</part>
```

A `.svg` file cannot be imported; paste the `d` of its paths.

## Textures

An image next to the file, tiled over every face. `texture-scale` is the
size of one tile in document units.

```xml
<part name="wall" color="#b0553a" texture="brick.jpg" texture-scale="215">
  <extrude height="2400"><rect width="3000" height="200"/></extrude>
</part>
```

PNG or JPEG, in the entry file's folder or below it, one per part.
Without `texture-scale` the image fits once across the part. It is
appearance only: `color` stays for viewers without textures, and no
export, volume or check changes. See `examples/showcase-texture`.
