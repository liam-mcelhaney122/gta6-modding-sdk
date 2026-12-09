# Draw layer and native menu: Python and Luau

The Python and Luau side of the draw layer (API 0.7). The C ABI, the C++ helpers (`gta6mod/draw.hpp`,
`gta6mod/menu.hpp`), the limits and the in-game evidence are in `draw.md`.

The model is the same in every language:

- The game draws your boxes, text and images itself, with its own script draw list. They show in captures and
  need no overlay.
- What you draw lasts **one frame**. Draw it again on every script tick (`Mod.loop` / `m.loop`).
- The canvas is **1920 x 1080 units**, with (0, 0) at the top-left and y going down, whatever the game's resolution.
  A rectangle is its top-left corner and its size.
- Draw only from a script tick. Never draw from a `gta6mod.ui` / `@gta6/ui` frame function: the call returns false
  with status "not on the script thread".
- Each rectangle, text or image is one entry. A plugin may draw 200 entries per frame by default. After that,
  drawing calls return false and draw nothing. `screen().items_left` tells you how many entries are left.
- A drawing call returns **true** when the game will draw it. When a call returns false, `status()` tells you why.

Status: the Python and Luau layers are tested against the mocks only (pure Python mock, `gta6mod_mock.dll`, Luau
runner, in-game Python host test). **They have not been run in the game.**

## Python: `gta6mod.draw`

```python
from gta6mod import draw
from gta6mod.game import Mod

m = Mod("hud")

@m.loop
def hud():                                                    # every tick
    draw.rect(100, 100, 400, 60, draw.Color(0, 0, 0, 160))   # dark see-through box
    draw.text("Hello from my mod", 120, 112)                  # white, Segoe UI, 32 units high
    draw.text("Speed: 120 km/h", 120, 180, draw.yellow, size=40, bold=True, shadow=True)
```

| Function | What it does |
|---|---|
| `draw.rect(x, y, w, h, color)` | A filled rectangle. |
| `draw.outline(x, y, w, h, thickness, color)` | A rectangle outline made of four rectangles. |
| `draw.text(s, x, y, color=white, style=None, **style)` | UTF-8 text. `"\n"` starts a new line. `x` depends on the alignment; `y` is the top. |
| `draw.text_size(s, style=None, **style)` | `Size(w, h)` in canvas units. Returns `Size(0, 0)` when the text cannot be measured. |
| `draw.image(w, h, pixels, stride=0)` | Makes an `Image` from RGBA bytes (R, G, B, A per pixel, rows top to bottom). It returns an empty `Image` on failure. |
| `draw.layer(n)` | Sets the draw order for what you draw next in this tick: 0..11, or -1 for the game's order. Which values put your drawing above the HUD is not measured yet. |
| `draw.screen()` | `Screen(width, height, pixel_width, pixel_height, items_left, frame)` |
| `draw.available()` | True when the runtime's draw layer is running. |
| `draw.status()` / `draw.status_text()` | Why the last call returned False. The status is a g6_status number: 1 invalid argument, 5 not on the script thread, 8 no draw layer, 100 the budget is used up or the game refused. |

**Colours.** A colour can be:
- `draw.Color(r, g, b, a=255)`, with each value 0..255 (`a` 0 is invisible),
- `draw.Color.hex(0x2F6FB0, alpha=255)`,
- an `(r, g, b[, a])` tuple,
- an int `0xRRGGBBAA`.

`Color` has `.with_alpha(a)` and `.rgba()`. The named colours are the C++ ones: `white`, `black`, `red`, `green`,
`blue`, `yellow`, `grey`, `transparent`.

**Text style.** You can pass the style as keywords or as `draw.TextStyle(...)`. The fields and their defaults are
the C++ `TextStyle` ones:
- `size=32`: the line height in canvas units,
- `font=None`: Segoe UI,
- `bold=False`,
- `italic=False`,
- `shadow=False`,
- `align="left"`: `"left"`, `"center"` or `"right"`,
- `weight=0`: 100..900 overrides `bold`.

Text images are cached, so drawing the same text every tick costs no new image.

**Images.**

```python
logo = draw.image(64, 64, pixels)             # pixels: 64 * 64 * 4 bytes
logo.draw(1800, 40, 64, 64)                   # stretched to 64 x 64 units, tint white
logo.draw_ex(900, 500, 128, 128, rotation=45, tint=draw.Color(255, 255, 255, 128), u1=0.5)   # left half, rotated
logo.destroy()                                # or: with draw.image(...) as logo: ...
```

An `Image` lives until `destroy()`, the end of its `with` block, or the plugin's unload. The garbage collector does
not free it. Python checks the size of `pixels` before the C side reads it.

`draw.Draw(backend.draw)` is the same API on one backend's layer, the C++ `g6::draw::Draw`. The module functions use
the current runtime's layer.

## Python: `gta6mod.menu`

`gta6mod.menu` is a port of `gta6mod/menu.hpp`. It has the same controls, key repeat (400 ms delay, then every
90 ms), claims while open, layout and colours. On `gta6mod_mock.dll` it draws the same transcript as the C++ menu,
line for line.

```python
from gta6mod.game import Mod, player

m = Mod("trainer")
menu = m.menu("My Trainer")      # registers the menu keys; they are released when the mod stops
god, speed, weather = False, 1.0, 0

@m.loop
def show_menu():
    global god, speed, weather
    if not menu.begin():         # False while the menu is closed
        return
    god = menu.toggle("God mode", god, "You take no damage")
    if menu.button("Heal"):
        player.ped().heal()
    speed = menu.slider("Speed", speed, 0.5, 3.0, 0.25)
    weather = menu.choice("Weather", weather, ["Sunny", "Rain", "Fog"])
    if menu.submenu("Vehicles"):  # True while that page is the one shown
        if menu.button("Spawn a car"):
            ...
        menu.end_submenu()       # only after a submenu() that returned True
    menu.end()                   # draws the menu
```

- **Value rows return the new value.** Python has no references, so you write `god = menu.toggle(...)`. The C++
  rows change the value in place and return whether it changed.
- `button` returns True on the tick the row is chosen.
- `slider(label, value, minimum, maximum, step=1, format=None, description="")`:
  - When all four numbers are ints and there is no `format`, it is a whole-number slider shown as `< 5 >`.
  - Otherwise the value is shown with `format` (printf style, default `"%.2f"`).
- `choice` takes a list of names and a 0-based index.
- `info(label, value)` shows a value; selecting it does nothing.
- **Submenus** use the C++ form: `if menu.submenu(...):` ... `menu.end_submenu()`.
- `Menu(title, style=MenuStyle(...), backend=None)` makes a menu yourself. `MenuStyle` has the C++ fields (`x`, `y`,
  `width`, `visible_rows`, the colours, `font`). Call `menu.release()` when you are done. `Mod.menu` does that for you
  when the mod stops.

**Controls.** These are the defaults. Players can rebind them in `gta6mod_input.ini` under
`menu.<title as a slug>.open|up|down|left|right|select|back`; for "My Trainer" that is `menu.my_trainer.*`.

| Control | Keys and buttons |
|---|---|
| Open / close | F4, or RB + D-pad left |
| Up / down | arrows, Num8 / Num2, D-pad, left stick |
| Change a value | Left / Right, Num4 / Num6, D-pad, left stick |
| Select | Enter, Num5, A |
| Back | Backspace, Num0, B |

While the menu is open, its keys are held back from the game. This needs LarpCity's input page; without it, the
game sees them too.

Example: `sdk/examples/python/trainer_native_menu.py`.

## Luau: `@gta6/draw`

```lua
local draw = require("@gta6/draw")
local game = require("@gta6/game")
local m = game.mod("hud")

m.loop(function()
	draw.rect(100, 100, 400, 60, draw.rgba(0, 0, 0, 160))
	draw.text("Hello from my mod", 120, 112)
	draw.text("Speed: 120 km/h", 120, 180, draw.yellow, { size = 40, bold = true, shadow = true })
end)
```

**Colours** are numbers `0xRRGGBBAA`:
- `draw.rgba(r, g, b, a?)` builds one,
- `draw.hex(0xRRGGBB, alpha?)` builds one from a hex colour,
- `draw.withAlpha(color, a)` changes the opacity.

The named colours are `draw.white`, `black`, `red`, `green`, `blue`, `yellow`, `grey` and `transparent`.

**Style tables** have the Python fields, and every field is optional: `{ size, font, bold, italic, shadow, align,
weight }`.

| Function | Returns |
|---|---|
| `draw.rect(x, y, w, h, color)`, `draw.outline(x, y, w, h, thickness, color)` | boolean |
| `draw.text(text, x, y, color?, style?)` | boolean (a bad `align` is an error) |
| `draw.textSize(text, style?)` | `w, h` (`0, 0` when it cannot be measured) |
| `draw.createImage(w, h, pixels, stride?)` | an image id, or nil. `pixels` is a string or a `buffer` of RGBA bytes. |
| `draw.image(id, x, y, w, h, tint?)` | boolean |
| `draw.imageEx(id, x, y, w, h, { rotation, tint, u0, v0, u1, v1 }?)` | boolean |
| `draw.destroyImage(id)` | boolean |
| `draw.layer(n)` | boolean |
| `draw.screen()` | `{ width, height, pixelWidth, pixelHeight, itemsLeft, frame }` |
| `draw.available()`, `draw.status()` | boolean; why the last call failed, in words |

Types: `sdk/luau/types/draw.luau`.

## Luau: `@gta6/menu`

`@gta6/menu` has the same behaviour as the C++ and Python menus. It is written in Luau over `@gta6/draw` and
`@gta6/input`.

```lua
local game = require("@gta6/game")
local m = game.mod("trainer")
local menu = m.menu("My Trainer")              -- or require("@gta6/menu").new(title, style?)
local god, speed, weather = false, 1.0, 1

m.loop(function()
	if not menu.begin() then return end
	god = menu.toggle("God mode", god, "You take no damage")
	if menu.button("Heal") then game.player.ped():heal() end
	speed = menu.slider("Speed", speed, 0.5, 3.0, 0.25)
	weather = menu.choice("Weather", weather, { "Sunny", "Rain", "Fog" })
	if menu.submenu("Vehicles") then
		if menu.button("Spawn a car") then ... end
		menu.endSubmenu()
	end
	menu.endMenu()
end)
```

The Luau menu differs from the Python one in three ways:
- `end` is a Luau keyword, so the closing call is **`menu.endMenu()`**.
- `choice` indexes count from **1**.
- A slider with no format shows whole numbers as whole numbers when the value, the limits and the step are all whole.

The menu functions are called with a dot (`menu.begin()`), as in `game.mod`. You can pass `style` as a table of any
`Style` fields; the colours are numbers. `menu.release()` gives the keys back; `m.menu` calls it when the mod stops.

Example: `sdk/luau/examples/native_menu/init.luau`, the twin of the Python example.

## Offline

**The pure Python mock** (`runtime.use_mock()`):
- `backend.draw` is `PyDraw`, a port of the C engine (`gta6mod/draw_engine.py`).
- It applies the same rules, budget, image handles, text cache and expiry, and texture numbering, and writes the
  same transcript format: `rect X Y W H #RRGGBBAA`, `text "..." X Y W H`,
  `image N X Y W H #RRGGBBAA [uv ...] [rot DEG]`, `layer N`.
- **Text sizes are estimates.** This mock has no font rasteriser, so the X, W and H of text lines, and
  `text_size`, differ from the C mock. Tests that check exact text sizes must use the C mock.

**The C mock** (`runtime.use_cabi("gta6mod_mock.dll")`):
- `backend.draw` is `CDraw` over the real engine with Windows GDI text.

**On both mocks:**
- `backend.draw.transcript` is what was drawn since the last `step()`.
- `backend.draw.last_frame` is what was drawn before the latest `step()`.
- `scenario.drive(..., after_tick=fn)` calls `fn(t)` after each tick's scripts, which is where a tick's drawing can
  be read.
- `python -m gta6mod run <mod.py> --press KEY_F4@96 ... --print-draw` prints the last tick's drawing.
- `--press KEY_...` now also works with `--backend cabi:<dll>`.

**The Luau runner** reads the transcript after each tick. It has these options:
- `--expect-draw TEXT`: some tick drew a line containing TEXT,
- `--print-draw`: print the last tick's drawing,
- `--draw-log FILE`: write a draw log,
- `--expect-draw-log FILE`: fail unless the draw log equals FILE.

A draw log is run-length encoded by mock time, in the `tests/ui` format.

**Parity file.** `sdk/tests/draw/native_menu.draw.txt` is the draw log of the native_menu example under one key
script. Four runs must equal it, and these four tests check that:
- the C++ `menu.hpp` twin, `tests/c/menu_draw_log.cpp` (ctest `menu_draw_log`),
- the Luau example (`luau_example_native_menu`),
- the Python example on `gta6mod_mock.dll` (`test_menu.py`),
- the in-game Python host (`g6_python_test` scenario `native_menu`).

The pure Python mock matches it except for text positions and sizes. The text sizes in the file come from GDI with
Segoe UI, so a machine with other fonts writes other text lines.

## Not established

- Which `layer` values put drawing above the game's HUD. This is not measured, as in the C ABI.
- Everything here runs against the mocks only. The runtime's draw layer has not been run in the game from Python
  or Luau.
