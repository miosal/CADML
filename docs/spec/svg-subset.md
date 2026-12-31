# Path data

The `d` attribute of `<path>` is SVG path data, all commands included.
SVG's transforms, styles and presentation attributes are not part of it.

## 1. Commands

| Command | Meaning |
|---|---|
| `M x,y` | Move to `(x, y)` and begin a sub-path |
| `L x,y` | Line |
| `H x`, `V y` | Horizontal, vertical line |
| `A rx ry rotation large-arc sweep x,y` | Arc (§5) |
| `C x1,y1 x2,y2 x,y` | Cubic Bezier curve with two control points |
| `S x2,y2 x,y` | Cubic; the first control point mirrors the one before (§6) |
| `Q x1,y1 x,y` | Quadratic Bezier curve |
| `T x,y` | Quadratic; the control point mirrors the one before (§6) |
| `Z` | Close the sub-path with a line back to its `M` |

In lower case, coordinates are relative to the current point.

### 1.1 Sub-paths

Each `M` starts a new outline. So does a drawing command straight after
`Z`, from the point `Z` returned to. A sub-path of fewer than three
points encloses nothing and is left out.

In `<extrude>` and `<revolve>` the outlines make one profile by the
even-odd rule: an outline that lies inside an odd number of the others is
a hole, any other is solid, whichever way each is drawn.

```xml
<!-- a 10 x 10 plate with a 4 x 4 hole, and a separate 2 x 2 island -->
<path d="M 0,0 L 10,0 10,10 0,10 Z  M 3,3 L 7,3 7,7 3,7 Z  M 20,0 l 2,0 0,2 -2,0 Z"/>
```

`<sweep>`, `<shell>` and the `<sketch>` sections of a `<loft>` take one
outline; more is an error. An outline that crosses itself or another
outline is an error too; outlines may touch.

### 1.2 Path data that cannot be read

An unknown command letter, a command with too few numbers, numbers with
no command (at the start, or after `Z`) and a path that does not start
with `M` are errors that name the text and its position. In a document
that declares a version before 0.4 they are warnings, and the path is
used up to that text.

## 2. Repeated commands

A command followed by more numbers than it takes is repeated:
`L 10,0 20,0 30,0` is three lines. After `M`, further pairs are lines.

## 3. Numbers

Separated by commas or spaces, or by nothing where that is clear: `M0,0`,
`1-2` is `1 -2`, `.5.5` is `0.5 0.5`. The decimal separator is a point.
A number may be an expression in braces.

## 4. Closing

End every outline with `Z`. One left open is closed with a straight line
and reported: an error from 0.4, a warning before.

## 5. Arcs

`rx` and `ry` are the radii, `rotation` the angle of the ellipse in
degrees, `large-arc` is `1` for the longer way round. As in SVG, radii
too small to reach the end point are enlarged, and a radius of 0 gives a
line.

`sweep` is defined for SVG's y axis, which points down. CADML's points
up, so outside `<svg>`, `1` turns **counter-clockwise** and `0`
clockwise. `M 0,0 L 4,0 A 4 4 0 0 1 0,4 Z` is the quarter disc of radius
4 (area 12.57); with sweep `0` it is the square corner outside that disc
(area 3.43).

Arcs and Bezier curves are cut into straight pieces by the curve
accuracy of [language.md §5.2](language.md#52-2d-primitives), a Bezier
curve into at most 256.

## 6. Smooth curves

`S` takes its first control point by mirroring the second control point
of the curve before in the current point; `T` does the same with the
control point of the quadratic before. When the command before is not of
the same kind (`C`/`S` for `S`, `Q`/`T` for `T`), the control point is the
current point, so a lone `T` is a straight line.

## 7. Direction

Draw the first outline counter-clockwise, x to the right and y up. A
clockwise one is turned round with a warning. It is usually a path pasted
from an SVG file: wrap it in `<svg>`, which flips y.
