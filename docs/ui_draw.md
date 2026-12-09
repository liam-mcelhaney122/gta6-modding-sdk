# HUD drawing (`g6_ui_draw_api`, UI ABI 1.1)

Shapes and text drawn straight into the overlay's Dear ImGui draw lists: gauges, meters, markers, HUD text. It is
part of the UI overlay (`g6ui.dll`, `[ui] overlay=1`, runtime/loader/README.md "UI overlay"), not the game's own
script draw list. The same API exists in C (`gta6mod.h`, "HUD drawing"), Python (`gta6mod.ui.draw`), Luau
(`ui.draw` of `@gta6/ui`) and, through the C table, C++.

**What is verified, and where.** Everything below is checked offline only: `ui_test.exe` draws every primitive on a
D3D12 swap chain of its own (the hardware adapter and WARP), reads the ImGui draw lists and pixels back, and checks
clip, layers, bad input, the budget and table compatibility; the mocks and the transcript tests check the script
layers. Nothing here has been drawn in the game yet: that the overlay's HUD shows over the game picture, at the
game's back-buffer size, and what it costs per frame there, still needs a live check (see "Live checks").

## Model

- Draw from a frame callback. For a HUD register it with `G6_UI_FRAME_ALWAYS` (Python `@ui.hud("name")`, Luau
  `ui.hud(name, fn)`): it then runs also while the menu is hidden, and gets no input. Frame callbacks run on the
  render thread in game (C, C++, Luau): natives fail there; keep the values a HUD shows in variables a script tick
  updates.
- **Coordinates**: back-buffer pixels (`g6_ui_frame.display_w` x `display_h`), origin top-left, x right, y down.
  Use `display_h / 1080` (or the viewport) as the scale for resolution-independent HUDs; the size can change at any
  frame (window resize, mode change).
- **Angles**: radians. 0 points right (+x, 3 o'clock) and a growing angle turns **clockwise on screen** (y is
  down): pi/2 points down, -pi/2 up. An arc from `a0` to `a1` is drawn clockwise when `a1 > a0`, counter-clockwise
  when `a1 < a0`; a span beyond 2*pi draws the full circle. A gauge angle `deg` measured from 12 o'clock clockwise
  (as `sdk/examples/manual_transmission/gauges`) is `deg * pi / 180 - pi / 2`.
- **Colors**: packed RGBA bytes, `G6_UI_RGBA(r, g, b, a)`: r in bits 0-7, g 8-15, b 16-23, a 24-31 (ImGui's
  `IM_COL32` order). Scripts may also pass `(r, g, b[, a])` floats 0..1 (Python) / `{ r, g, b [, a] }` (Luau),
  converted as `floor(clamp(v, 0, 1) * 255 + 0.5)`; `draw.rgba(r, g, b, a=255)` packs bytes.
- **Layers**: `G6_UI_LAYER_BACKGROUND` is under every ImGui window (and over the game), `G6_UI_LAYER_FOREGROUND`
  over every window. Each frame callback starts on the background layer; `set_layer` changes it until the callback
  returns.
- **Clip rects**: `push_clip_rect(x0, y0, x1, y1)` clips what follows on the current layer to the rectangle,
  intersected with the current clip; `pop_clip_rect` undoes the last push of this callback (on the layer it was
  pushed on). At most 32 deep. What a callback leaves pushed is popped by the overlay and logged.
- **Text** uses the overlay's font, Dear ImGui's default bitmap font (ProggyClean, 13 px). `size_px` 0 is that size
  times the overlay's scale (`font_size` of the viewport); other sizes scale the bitmap, so very large text is soft.
  `align` is one horizontal value (`LEFT`, `CENTER`, `RIGHT`) or-ed with one vertical (`TOP`, `MIDDLE`, `BOTTOM`):
  (x, y) is that point of the text block; each line of a multi-line text is aligned on its own. Text is UTF-8 up to
  its first NUL; characters the font lacks draw as its fallback glyph.
- `text_size(size_px, text)` measures as ImGui does (no wrapping; one line per `\n`). `viewport()` gives the back
  buffer size, the game window's DPI scale and the font size of the last frame. Both work on **any thread** (they read
  a copy the overlay publishes each frame) and answer `G6_E_NOT_IMPLEMENTED` until the overlay has drawn a frame.

## C

```c
const g6_ui_api*      ui = g6_ui_get(host);        /* NULL: no UI layer */
const g6_ui_draw_api* d  = g6_ui_draw_get(ui);     /* NULL: runtime of UI ABI 1.0 (widgets still work) */

static void G6_CALL hud(const g6_ui_frame* f, void* user) {
    const float s = f->display_h / 1080.f, cx = f->display_w - 165 * s, cy = f->display_h - 165 * s;
    d->circle_filled(cx, cy, 147 * s, G6_UI_RGBA(11, 14, 20, 199), 0);
    d->ring_filled(cx, cy, 136 * s, 141 * s, 0.f, 0.785f, G6_UI_RGBA(255, 59, 48, 255), 0);   /* red zone */
    d->text(cx, cy + 40 * s, 36 * s, G6_UI_RGBA(255, 255, 255, 255), G6_UI_ALIGN_CENTER | G6_UI_ALIGN_MIDDLE, "3");
}
g6_ui_frame_desc desc = { sizeof desc, G6_UI_FRAME_ALWAYS, "rpm", hud, NULL };
ui->frame_register(&desc, &id);
```

| entry | |
|---|---|
| `viewport(g6_ui_viewport*)` | any thread; `display_w/h`, `dpi_scale` (window DPI / 96), `font_size`, `frame` |
| `text_size(size_px, text, &w, &h)` | any thread |
| `set_layer(layer)` | `G6_UI_LAYER_BACKGROUND` / `FOREGROUND` |
| `push_clip_rect(x0, y0, x1, y1)`, `pop_clip_rect()` | |
| `line(x0, y0, x1, y1, rgba, thickness)` | |
| `polyline(points, count, rgba, thickness, flags)` | 2..4096 points; `G6_UI_POLYLINE_CLOSED` |
| `convex_poly_filled(points, count, rgba)` | 3..4096 points of a **convex** polygon (a concave one fills wrongly) |
| `circle(cx, cy, r, rgba, segments, thickness)`, `circle_filled(cx, cy, r, rgba, segments)` | segments 0 = automatic, else 3..512 |
| `arc(cx, cy, r, a0, a1, rgba, segments, thickness)` | segments count for a full circle, scaled to the span |
| `ring_filled(cx, cy, r_inner, r_outer, a0, a1, rgba, segments)` | filled ring sector; `r_inner` 0 = pie slice |
| `rect(x0, y0, x1, y1, rgba, rounding, thickness)`, `rect_filled(..., rgba, rounding)` | corners in any order |
| `text(x, y, size_px, rgba, align, text)` | |

Draw calls return 1 when drawn, 0 when not: outside a frame callback (a no-op, logged once per process), bad input,
or over the budget.

**Bad input** (all implementations refuse exactly the same calls: `runtime/src/ui_draw_check.h`): a non-finite
number; `|x|`, `|y|` above `G6_UI_DRAW_MAX_COORD` (1e6); a radius or rounding below 0 or above 1e6; thickness not in
(0, 256]; `|angle|` above 1e4; segments not 0 or 3..512; text size not 0 or 1..512; a point count out of range; text
NULL or longer than 4096 bytes; a NULL point array; unknown layer, align or polyline flag bits; `r_inner >= r_outer`;
popping with nothing of this callback pushed; clip rects deeper than 32. In C the call returns 0 and the overlay logs
the first rejection of a callback's frame (5 problem lines per frame entry, then quiet). Python raises `ValueError`
(`TypeError` for a bool as a color), Luau raises an error, both before anything is drawn.

**Budget**: per plugin (the frame's owner; Python mods all share the `g6_python` plugin's) and frame,
`G6_UI_DRAW_MAX_VERTICES` (65,536) vertices and `G6_UI_DRAW_MAX_CALLS` (16,384) draw calls. A call that starts under
the budget completes; later calls of that frame return 0. The first overrun of each plugin is logged.

C++: the table is plain C; `g6::ui::Ui::draw()` (gta6mod/ui.hpp) returns it.

## Python

```python
from gta6mod import ui
from gta6mod.ui import draw

@ui.hud("rpm")
def rpm(frame):
    s = frame.height / 1080
    cx, cy = frame.width - 165 * s, frame.height - 165 * s
    draw.circle_filled(cx, cy, 147 * s, (0.043, 0.055, 0.078, 0.78))
    draw.ring_filled(cx, cy, 136 * s, 141 * s, 0.0, 0.785, draw.rgba(255, 59, 48))
    draw.text(cx, cy + 40 * s, "3", size=36 * s, align="center", valign="middle")
```

`draw.line(x0, y0, x1, y1, color, thickness=1)`, `polyline(points, color, thickness=1, closed=False)`,
`convex_poly_filled(points, color)`, `circle(cx, cy, r, color, thickness=1, segments=0)`,
`circle_filled(cx, cy, r, color, segments=0)`, `arc(cx, cy, r, a0, a1, color, thickness=1, segments=0)`,
`ring_filled(cx, cy, r_inner, r_outer, a0, a1, color, segments=0)`, `rect(x0, y0, x1, y1, color, rounding=0,
thickness=1)`, `rect_filled(x0, y0, x1, y1, color, rounding=0)`, `text(x, y, text, color=WHITE, size=0,
align="left", valign="top")`, `set_layer("background" | "foreground")`, `push_clip_rect` / `pop_clip_rect` /
`with draw.clip(x0, y0, x1, y1):`, `text_size(text, size=0) -> (w, h)`, `viewport() -> Viewport | None`,
`available()`, `rgba(r, g, b, a=255)`, `to_rgba(color)`, `WHITE`, `BLACK`. Each draw call returns True when the
backend took it.

In game (`g6_python.dll`) the calls are recorded with the frame function once per script tick and replayed by the
runtime every frame (python_host.md "Python UI", wire version 2): a HUD shows the values of the last tick, and the
first program of a frame takes `frame.width/height` from the overlay's viewport (0 x 0 if the overlay has not drawn
yet). `text_size` and `viewport` ask the runtime directly (`g6_ui_retained_text_size/viewport`).

## Luau

```lua
local ui = require("@gta6/ui")
local draw = ui.draw
ui.hud("rpm", function(frame)
	local s = frame.height / 1080
	local cx, cy = frame.width - 165 * s, frame.height - 165 * s
	draw.circleFilled(cx, cy, 147 * s, { 0.043, 0.055, 0.078, 0.78 })
	draw.ringFilled(cx, cy, 136 * s, 141 * s, 0, 0.785, draw.rgba(255, 59, 48))
	draw.text(cx, cy + 40 * s, "3", { size = 36 * s, align = "center", valign = "middle" })
end)
```

`draw.line(x0, y0, x1, y1, color [, thickness])`, `polyline(points, color [, { thickness, closed }])`,
`convexPolyFilled(points, color)`, `circle(cx, cy, r, color [, { thickness, segments }])`,
`circleFilled(cx, cy, r, color [, { segments }])`, `arc(cx, cy, r, a0, a1, color [, { thickness, segments }])`,
`ringFilled(cx, cy, rInner, rOuter, a0, a1, color [, { segments }])`, `rect(x0, y0, x1, y1, color [, { rounding,
thickness }])`, `rectFilled(x0, y0, x1, y1, color [, { rounding }])`, `text(x, y, text [, { color, size, align,
valign }])`, `setLayer(name)`, `pushClipRect` / `popClipRect`, `textSize(text [, size])`, `viewport()`,
`available()`, `rgba(r, g, b [, a])`, `WHITE`, `BLACK`. Points are `{ { x, y }, ... }`. Types: `sdk/luau/types/ui.luau`.

## Compatibility

`g6_ui_api` (UI ABI 1.0) gained one trailing entry, `draw`, and `G6_UI_ABI_MINOR` is 1. `g6_ui_get` now requires only
the 1.0 table size (`G6_UI_API_SIZE_1_0`), and `g6_ui_draw_get` reads `draw` only when the table's `size` covers it,
so:

- a plugin built before 1.1 on a 1.1 runtime: its own `g6_ui_get` compares `size` with the smaller 1.0 `sizeof` and
  accepts the table; the 1.0 entries keep their offsets;
- a plugin built with 1.1 on a 1.0 runtime: `g6_ui_get` returns the table (widgets work), `g6_ui_draw_get` NULL;
- a 1.1 runtime with a 1.0 `g6ui.dll`: the runtime copies the shorter table by its size (no drawing for plugins);
- the drawing table itself only grows at the end; readers check its `size` against `G6_UI_DRAW_API_SIZE_1_1`.
- the retained Python format is version 2 (drawing commands); the runtime still accepts version-1 programs, and the
  Python side writes version 1 and turns drawing off when the runtime reports 1.

`ui_test.exe` checks the first two directions against the real `g6ui.dll`; `test_ui_draw.py` checks a 1.0-sized table
and a version-1 retained runtime.

## Mock transcript

The C mock (`runtime/src/mock_backend.c`) and the Python mock (`runtime/mock_ui.py`) write one line per drawing call
(numbers `%.1f` of the C float, angles `%.3f`, colors `#rrggbbaa`, text with `\n` written as `\n`):

```
draw layer background|foreground
draw clip X0,Y0 X1,Y1                       draw unclip
draw line X0,Y0 X1,Y1 #c w=T
draw polyline N points from X,Y open|closed #c w=T
draw convex_poly_filled N points from X,Y #c
draw circle CX,CY r=R #c seg=S w=T          draw circle_filled CX,CY r=R #c seg=S
draw arc CX,CY r=R A0..A1 #c seg=S w=T
draw ring_filled CX,CY r=RI..RO A0..A1 #c seg=S
draw rect X0,Y0 X1,Y1 #c round=R w=T        draw rect_filled X0,Y0 X1,Y1 #c round=R
draw text X,Y size=S #c left|center|right top|middle|bottom TEXT
draw <entry> rejected: <reason>             (C callers only; counted as a mock UI error)
```

A clip rect left pushed is an error (`error: ui frame '<name>' left N clip rect(s) pushed`). The mock font is 13 px
with a 7 px advance (`text_size`), the viewport 1920x1080 at DPI scale 1. Example and parity:
`sdk/examples/python/hud_gauge.py` and `sdk/luau/examples/hud_gauge` write `sdk/tests/ui/hud_gauge.ui.txt` (Luau
runner `--expect-ui-log`, `test_ui_draw.py` immediate and retained, `g6_python_test` "ui_hud_gauge").

## Live checks (not done)

1. `[ui] overlay=1`, a C plugin or `hud_gauge.py` with the menu hidden: the dial shows in the lower right over the
   game picture and follows a resize (the back buffer, not the window, is the coordinate space).
2. Mouse and menu: with the menu shown the background-layer HUD is under the menu windows, the foreground layer over.
3. Cost: the overlay's frame time with the gauge against without (vertex count from the ImGui metrics).
4. DPI: `viewport().dpi_scale` on a display above 100 %.
