# Coordinates and units

## 1. Axes

Right-handed, z up: `+x` to the right, `+y` away from the viewer of a
front view, `+z` up. Angles are in degrees. A positive rotation follows
the right-hand rule: counter-clockwise when the axis points at you.

| Transform | Takes +z to |
|---|---|
| `rotate(90, 0, 1, 0)` | +x |
| `rotate(-90, 0, 1, 0)` | −x |
| `rotate(-90, 1, 0, 0)` | +y |
| `rotate(90, 1, 0, 0)` | −y |

In a `transform` the rightmost operation is applied first
([language.md §4.6](language.md#46-element-attributes)):
`translate(10, 0, 0) rotate(90, 0, 0, 1)` turns the child and then moves
it.

## 2. Profiles in space

| Where | profile x is | profile y is |
|---|---|---|
| `<extrude>` | x | y |
| `<revolve axis="z">` | distance from the z axis | z |
| `<revolve axis="y">` | distance from the y axis | y |
| `<revolve axis="x">` | **x** | distance from the x axis |
| `<sweep>` | outwards from the helix | z |
| `<sketch plane="xy">` | +x | +y |
| `<sketch plane="xz">` | **−x** | +z |
| `<sketch plane="yz">` | +y | +z |

[language.md §5.2](language.md#52-2d-primitives) gives the rule for a
`<sketch>` with an explicit `normal`.

## 3. Units

`units mm`, `cm`, `m`, `in` or `ft` is the unit of every length in the
file: attributes, params, path data. The default is `mm`. Angles are
degrees in every unit. A number carries no unit of its own.

Changing the `units` line converts nothing: the numbers stay and mean
something else, in Lua too.

From 0.4 an imported part is scaled to the units of the file that draws
it: a 10 mm bolt is 1 unit long in a `units cm` document. Values passed
on the instance are in the imported file's units. A document whose entry
file declares an older version is not scaled; the compiler warns.

Two things are in millimetres whatever the units, from 0.4: the curve
accuracy and the coordinates of an exported STL. A coordinate must lie
within ±1e12 document units.

## 4. Direction of outlines

Outlines are drawn counter-clockwise, seen from the side their normal
points to. A clockwise one is turned round with a warning, in every
version; inside `<svg>`, which flips y with `scale(1, -1, 1)`, it is
expected and there is no warning. The rule is for the first outline of a
`<path>`; holes and islands may be drawn either way.
