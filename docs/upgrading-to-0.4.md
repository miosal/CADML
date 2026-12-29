# Upgrading to CADML 0.4

For files that declare `version 0.3` or older.

## 1. Nothing has to change

A 0.3 file still compiles. What 0.4 treats as an error is a **warning**
in it, with the same text, and it builds what it built before, apart
from the corrections in section 2.

To move a file to 0.4:

1. Run `cadmlcheck file.cadml` and clear the warnings with the table in
   section 4.
2. Change its first line to `version 0.4`. A file can only import files
   of its own version or older, so begin with the files it imports, or
   leave those at 0.3.
3. Run `cadmlcheck` again. Curves are finer from 0.4, which can bring a
   finding that was not there before, and volumes of round parts move a
   little (section 3).

## 2. What is different even without touching a file

These were mistakes in the engine and are corrected for every version:

| Was | Is now |
|---|---|
| A mated part was never turned: only its position followed the ports | It is turned until the normals face each other and the `up` directions agree. An assembly whose ports already faced each other is unchanged |
| A `<port>` without `up` was an error once the part was used in an assembly | `up` is derived |
| Several sub-paths in one `<path>` were joined into one outline that crossed itself | Inner outlines are holes, separate ones are islands |
| An imported part read a param of the importing file when both had one of that name | It reads its own. Pass the value: `<bolt length="{length}"/>` |
| A value passed to a part did not reach a param derived from it, a loop bound or a helper `<def>` | It does |
| A `<def>` with a `<param>` of the name of a file param drew with the file's value in some places | The def's own param is used throughout |
| `min`/`max` of a param were checked against the default only | Every value the param ends up with is checked. A value passed on an instance that is outside is an error; a worked-out one is a warning in an older file |
| A revolve profile on both sides of the axis gave a solid of volume 0 | It is reported |
| A `<pattern>` with `axis="0 0 0"` put all copies in one place | It is an error |
| Scripts walked a table with `pairs` in an order that changed from run to run | The order is fixed |
| A texture could name any file ending in `.png` | The file must be a PNG or JPEG image |
| An import or `<stl src>` could name a file with any ending | `.cadml` or `.lua` for an import, `.stl` for a mesh |
| A fillet or chamfer left holes or loose slivers at a corner that is not square | The corner is cut whole |
| A `<cut>` steeper than the stock is long gave a wrong end | The cut is the plane asked for; one that comes out of the far end is reported |
| A `<shell>` in `units m` or `in` lost walls thinner than 0.01 | The wall asked for |
| A slot with fully round ends, or a notch or tab of a `<path>` that starts on another edge of the outline, gave a wrong solid | The outline drawn |
| A partial `<revolve>` with few `segments` turned too far: `segments="16" angle="45"` gave a solid twice too large | The angle written |
| Solids of one part that overlap, such as copies of a pattern closer than their size, were counted twice in its volume | They are joined: the same shape, the right volume |
| The wall of a `<shell>` around a `<circle>` was a little thicker than written | `thickness` |
| A `<shell>` around `<extrude symmetric="true">` stood from 0 to `height` | It stands from `-height/2` to `height/2`, like the `<extrude>` |
| A `<rect>` with fully round ends lost part of its volume when turned about a slanted axis, such as `rotate(90, 1, 1, 0)` | The outline drawn |
| `cadml.path` rounded coordinates to six digits, which moved points far from the origin | Every digit is kept |
| A file with only `<def>`s, without a `<part>` or `<assembly>`, compiled to nothing | It is an error |
| A `<loft>` section drawn clockwise was twisted against the others | Its points are paired from the same start |
| A `<sweep>` whose taper carries it through the axis was built, crossing itself | It is reported and not built |
| A `<sweep>` whose profile is wider than the helix radius was built, crossing itself | It is reported and not built |
| A `<path>` that did not begin with `M` started at the origin | It is reported and not drawn |
| A `<port up>` of `0 0 0` or along the normal was accepted | It is reported, and the derived `up` is used |
| The size of a solid was not limited | 2 000 000 triangles, 30 000 points to a `<path>`, and the other limits of [language.md §16](spec/language.md#16-limits) |
| Tools printed `warning: ...` | `file:line:column: warning[category]: ...`; exit code 1 for a design with errors, 2 for wrong use of the tool |

## 3. What changes when a file says `version 0.4`

- **Checks are errors.** Section 4 lists them. An element that reports
  an error hands on no solid.
- **Curves** stay within 0.005 mm of the true one, whatever the `units`.
  Before, a `<revolve>` and a `<sweep>` had 32 steps to a turn, a
  rounded `<rect>` corner 8 and a fillet 4 to a quarter. Volumes of
  turned and swept parts grow a little (0.7 % for a pulley of 60 mm) and
  meshes get more triangles. To keep an old count, write it:
  `<revolve axis="z" segments="32">`.
- **STL is in millimetres.** It used to hold the numbers of the
  document, so a part in `units cm` came out ten times too small in a
  slicer.
- **Units across files.** A part from a file with other `units` is
  scaled to the units of the file that draws it. Before, a 9 mm part
  imported into a `units cm` file was 9 cm. The compiler gives the
  factor when the part's file is older. An `<stl>` that `cadmlstl` wrote
  is now in millimetres: in a file with other `units`, scale it
  ([language.md §5.4](spec/language.md#54-stl-src)).

Curves, STL units and scaling go by the version of the entry file;
whether a finding is an error goes by the file the element is written
in.

## 4. The warnings, and what to do about each

| Warning in a 0.3 file | Before | After |
|---|---|---|
| `` `h-1` is read as one name, and no such name is declared `` | `height="{h-1}"` | `height="{h - 1}"` |
| `` `10mm`: a number cannot be followed by letters `` | `width="10mm"` | `width="10"` |
| `` <part> has no attribute `colour`; did you mean `color`? `` | `colour="red"` | `color="red"` |
| `<rect> needs ...` (a required attribute is missing or empty) | `<rect width="10"/>` | `<rect width="10" height="5"/>` |
| `a colour is #rgb, #rrggbb or one of ...` | `color="crimson"` | `color="#DC143C"` |
| `a name starts with a lowercase letter and holds only lowercase letters, digits and hyphens` | `<part name="01_Top">` | `<part name="top-01">` |
| `` param `b`: already declared on line 4 `` | two `param b` lines | one |
| `` `^` is not an operator `` | `{r^2}` | `{pow(r, 2)}` |
| `` `w` is a param of the entry file, not of this one `` | an imported file uses `{w}` without declaring it | `param w = 8` in that file, and `<lib w="{w}"/>` where it is used |
| `` `<x/>` is not defined in this file `` | an element that is no built-in, import or `<def>` | remove it, or import the file that has it |
| `` `g` is a global of an inline script, used from an imported Lua module `` | a `.lua` module calls a function of a `<script>` or of another module | pass the value as an argument, or move the function into the module |
| `the text ... is not inside an attribute and is not read` | a `param` line or loose words below the first `<` | move the line above the first `<`; comments there start with `#` |
| `` extrude: `height="0"` must be a number greater than 0 `` (also `r`, `width`, `radius`, `turns`) | a size of 0, used to switch a feature off | remove the element |
| `fillet: ... borders a curved face` / `the shape has an inside corner` | a fillet or chamfer that did nothing | apply it to the plain block before joining and cutting, or use `<rect rx>` |
| `fillet: select matched no edges` | a selector that chose nothing | correct or remove the modifier |
| `` chamfer: `angle="30"` is not supported `` | `angle="30"` | remove `angle`; the bevel is at 45 degrees |
| `` fillet: `radius="3"` is too large for this shape `` | cuts that crossed on a narrow face | a smaller size |
| `path: an outline crosses itself or another outline` | outlines that 0.3 ran together | split them into shapes and `<union>` them |
| `two outlines of its <path> are the same` | an outline drawn twice | remove one |
| `` <connect ...> closes a cycle whose closing transform disagrees `` | two mates that ask for different places | remove one, or correct the ports |
| `` port `foot`: `up` is 0 0 0 or runs along `normal` `` | `normal="+z" up="+z"` | `normal="+z" up="+x"`, or no `up` |
| `` <pattern type="circular"> does not read `spacing` `` (for `linear`: `angle`) | an attribute of the other type | remove it |
| `<cut> cuts nothing` | a `<cut>` of one child without `type` | `type="miter" angle="30"`, or remove the `<cut>` |
| `path: an outline does not end with Z` | `d="M 0,0 L 10,0 10,10"` | `d="M 0,0 L 10,0 10,10 Z"` |
| `` revolve: `angle="720"` is more than a full turn `` | an angle over 360 | `angle="360"` |
| `sweep: the profile is as tall as pitch` | turns that lie flat on each other | a slightly smaller profile, or a larger `pitch` |
| `hull: the shapes in it are flat` | a hull of profiles without height | give them a height |
| `helix: draws nothing by itself` | a `<helix>` outside a `<sweep>` | put it in the `<sweep>` beside the profile |
| `shell: works only on an <extrude>` | a shell around a revolve, a group or a boolean | shell the `<extrude>` itself, or subtract a smaller copy |
| `loft: section 1 has 64 vertices but section 0 has 4` | sections with different point counts | the same count in each, for instance equal `segments` |
| `part ... is empty` | a part of which nothing was built | fix the finding above it |
| `<part> holds no geometry` | `<part name="a"></part>` | remove it, or put a solid in it |
| `` param `b` comes to 12, which is above max=10 `` | a default or a worked-out value outside the bounds | correct the value or the bounds |
| `src` or `<sources>` in a hand-written file | copied from compiled output | remove them |
| `` `{w}{w}`: ... `` (two blocks side by side, or a digit beside one, where one number is needed) | `height="{w}{w}"` was `22` for w = 2 | `height="{w * w}"`, or what was meant |
| `` `20 mm`: ... ; read as `20` `` (also in `param` lines and values passed to instances) | `<bolt length="20 mm"/>` | `<bolt length="20"/>` |
| `<for values>`: a value with an operator outside braces, or read differently from 0.4 | `values="a+b"` | `values="{a + b}"` |
| `` <for steps> is `2.5`, which is not a whole number `` | `steps="{n / 2}"` | `steps="{floor(n / 2)}"` |
| `` <pattern axis="2 0 0">: ... multiply `spacing` by 2 `` | an axis that is not of length 1 | `axis="x"` and the spacing doubled |
| `` <extrude> in assembly `a` is not drawn `` | a solid written directly in an assembly | put it in a `<part>` or `<def>` and use that |
| an element that stands where it is not read | a `<circle>` directly in a `<part>` or `<difference>`, a `<sketch>` outside `<loft>`, a `<def>` in a `<def>` | put it where the message says: a 2D shape in an `<extrude>`, a `<def>` at the top level |
| `<extrude> is written inside the instance <b> and is not drawn` | elements inside an instance outside an assembly | write them beside the instance |
| `the file holds a control character or a byte that is not UTF-8` | a file saved in another encoding | save it as UTF-8 |

These stay warnings in 0.4:

- `profile polygon is wound clockwise`: reverse the order of the
  points, or wrap data pasted from an SVG file in `<svg>`.
- `cadmlcheck`: `part ... is in N loose pieces`, or holds a sheet of no
  thickness: let the pieces overlap, or make each a part.

## 5. Before and after

A 0.3 file that draws four kinds of warning:

```
# file: plate-old.cadml
# wrong
version 0.3
param w = 40
param t = 4

<part name="Plate_1" color="crimson">
  <difference>
    <extrude height="{t}"><rect width="{w}" height="20mm"/></extrude>
    <group transform="translate({w/2}, 10, -1)">
      <extrude height="{t+2}"><circle r="3"/></extrude>
    </group>
    <group transform="translate(5, 10, -1)">
      <extrude height="{t-t}"><circle r="2"/></extrude>
    </group>
  </difference>
</part>
```

The same part for 0.4:

```
version 0.4
param w = 40
param t = 4

<part name="plate-1" color="#DC143C">
  <difference>
    <extrude height="{t}"><rect width="{w}" height="20"/></extrude>
    <group transform="translate({w / 2}, 10, -1)">
      <extrude height="{t + 2}"><circle r="3"/></extrude>
    </group>
  </difference>
</part>
```

The second cutter is gone: its height `{t-t}` was read as the unknown
name `t-t`, so it never cut anything.

## 6. Compiled files

A `.fcadml` written by 0.3 is still read. Output of the 0.4 compiler has
the line `compiled` after `version`
([language.md §10.2](spec/language.md#102-the-compiled-line)).
