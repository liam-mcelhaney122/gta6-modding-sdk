# Draw layer and menus: UI drawn by the game

The draw layer lets a mod put boxes, text and images on screen **through the game's own renderer**. A menu
built on it (`gta6mod/menu.hpp`) looks and behaves like a game-style mod menu: keyboard or pad, pages, toggles,
sliders and choices.

| | Draw layer (this page) | ImGui overlay (`g6_ui_api`, `gta6mod/ui.hpp`) |
|---|---|---|
| Drawn by | the game (its script draw list) | our overlay on top of the swap chain |
| In the game's picture and captures | yes | no |
| Text | any installed font, turned into an image | ImGui fonts |
| Input | the input layer (keys and pad, claims) | mouse and keyboard while the overlay has focus |
| Runs on | the script tick | the render thread |
| Status | built and tested offline, **not yet run in game** | built and tested offline |

Contents: [Quick start](#quick-start) · [Drawing](#drawing) · [Menus](#menus) · [Limits](#limits-and-rules) ·
[Offline testing](#offline-testing) · [How it works](#how-it-works) · [Not yet known](#not-yet-known)

Python and Luau: see `draw_python_luau.md` (same functions, same behaviour).

## Quick start

A menu, in a C++ plugin (the whole plugin is `runtime/loader/plugins/g6nativemenu/g6nativemenu.cpp`):

```cpp
#include "gta6mod/menu.hpp"

g6::Menu menu;                       // in g6_plugin_load: menu.init(api, "My Trainer");
bool god = false;
float speed = 1.0f;
int weather = 0;

void G6_CALL tick(void*) {           // your script tick
    if (menu.begin()) {              // true while the menu is open
        menu.toggle("God mode", god, "You take no damage");
        if (menu.button("Heal")) heal();
        menu.slider("Speed", speed, 0.5f, 3.0f, 0.25f);
        menu.choice("Weather", weather, { "Sunny", "Rain", "Fog" });
        if (menu.submenu("Vehicles")) {
            if (menu.button("Spawn a car")) spawn_car();
            menu.end_submenu();
        }
        menu.end();                  // draws it
    }
    // ...apply god, speed and weather with natives here...
}
```

Press **F4** (or **RB + D-pad left**) in game to open it.

Plain drawing:

```cpp
#include "gta6mod/draw.hpp"
using namespace g6::draw;

Draw draw(api);                      // in g6_plugin_load

void G6_CALL tick(void*) {
    draw.rect(40, 900, 360, 120, Color(0, 0, 0, 160));                       // a dark see-through box
    draw.text("Gear 3", 60, 915, white, { .size = 48, .bold = true });
    draw.text("6200 rpm", 60, 970, yellow, { .size = 30, .shadow = true });
}
```

## Drawing

**The canvas.** Every position and size is on a 1920 × 1080 canvas, (0, 0) at the top-left corner, y going down,
whatever the game's real resolution. A rectangle is its top-left corner and its size. `draw.screen()` gives the
real resolution (`pixel_width`, `pixel_height`) and how many draw entries are left this frame (`items_left`).

**One frame.** What you draw lasts one frame. Draw it again on every script tick to keep it on screen. Nothing
needs to be removed: stop drawing it and it is gone.

**Colours** are `Color(r, g, b, a)` with 0..255 channels. `a` is the opacity (255 solid, 0 invisible). Also
`Color::hex(0xE5B53A)`, `color.with_alpha(128)` and the names `white`, `black`, `red`, `green`, `blue`, `yellow`,
`grey`. In the C ABI a colour is one number `0xRRGGBBAA` (`G6_RGBA(r, g, b, a)`).

| Call | Draws |
|---|---|
| `rect(x, y, w, h, color)` | a filled rectangle |
| `outline(x, y, w, h, thickness, color)` | a rectangle's border (4 rects) |
| `text(s, x, y, color, style)` | UTF-8 text; `\n` starts a new line; `y` is the top of the first line |
| `text_size(s, style)` | the size `text` would cover (no drawing; any thread) |
| `image(w, h, rgba)` → `Image` | an image from your RGBA pixels; `img.draw(x, y, w, h, tint)`, `img.draw_ex(..., rotation_deg, tint, u0, v0, u1, v1)` |
| `layer(n)` | draw order 0..11 for what you draw next this tick (see [Not yet known](#not-yet-known)) |

**Text style** (`TextStyle`; every field has a default): `size` (line height, default 32), `font` (any installed
font family, default Segoe UI), `bold`, `italic`, `shadow` (a dark drop shadow, easier to read over the game),
`align` (`Align::left`, `center` or `right`: what `x` means).

Each call returns `true` when the game will draw it; `draw.status()` says why not:

| Status | Meaning |
|---|---|
| `G6_E_NOT_IMPLEMENTED` | no draw layer: not `[runtime] mode=full`, `[draw] enabled=0`, an older runtime, or the build's checks failed |
| `G6_E_NOT_ON_SCRIPT_THREAD` | called outside a script tick (e.g. from an ImGui frame callback) |
| `G6_E_ONLINE_SESSION` | the single-player guard is closed |
| `G6_E_INVALID_ARG` | a size ≤ 0, a value that is not a number, an unknown image, an empty or too long text (1024 bytes) |
| `G6_E_INTERNAL` | the frame's entry budget is used up, or the game refused to make the image |

Drawing something entirely off the canvas, or with opacity 0, is not an error: it just draws nothing.

## Menus

`g6::Menu` is immediate-mode: every tick you call `begin()`, one function per row, then `end()`. The menu shows
your current values because the rows are rebuilt each tick, and you never store menu objects.

| Row | What it does |
|---|---|
| `button(label, description)` | `true` on the tick it is chosen |
| `toggle(label, bool&, description)` | On / Off; Select, Left or Right flips it; `true` when it changed |
| `slider(label, float&, min, max, step, format, description)` | Left / Right change it by `step` within min..max |
| `slider(label, int&, min, max, step, description)` | the same for whole numbers |
| `choice(label, int& index, {"A", "B"}, description)` | Left / Right cycle through the options (wraps) |
| `info(label, value)` | shows a value; selecting it does nothing |
| `submenu(label, description)` | opens a page: `true` while that page is shown, then add its rows and call `end_submenu()` |

Within one page, give every submenu its own label: a page is found by its label. The description of the
selected row is shown under the menu. `menu.is_open()`, `menu.set_open(bool)` and
`menu.style()` (position, width, visible rows, colours, font: `MenuStyle`) are there when you need them.

**Controls.** The menu registers seven input actions named `menu.<title>.<what>` (for "My Trainer":
`menu.my_trainer.up`, ...). Players can rebind them in `gta6mod_input.ini` (see `input.md`).

| Action | Default keys | Default pad |
|---|---|---|
| open / close | F4 | RB + D-pad left |
| up / down | Up, Down, Num8, Num2 | D-pad up / down, left stick |
| change | Left, Right, Num4, Num6 | D-pad left / right, left stick |
| select | Enter, Num5 | A |
| back (closes on the main page) | Backspace, Num0 | B |

Holding up, down, left or right repeats after 0.4 s, every 0.09 s. Up from the first row goes to the last. While
the menu is open its keys are claimed, so the game does not also act on them. Claiming needs LarpCity's input page
(`input.md`); without it the game sees the keys too.

The menu uses about 4 draw entries plus 2 per visible row (about 30 for 10 rows), far below the budget.

### Native look

![The Mods menu in the native theme](images/mod_menu_settings_demo.png)

`g6::native_menu_style()` gives a look closer to the game's own menus: a dark see-through panel under a thin
accent strip, an uppercase title with a small subtitle above it, section headings, check boxes for toggles, a bar
for sliders, `‹ value ›` only on the selected row, a scroll bar, a description bar, and control hints. It uses the
Bahnschrift font (part of Windows 10 and 11) and falls back to Segoe UI.

```cpp
g6::MenuStyle style = g6::native_menu_style(g6::draw::Color::hex(0xE8457A));   // your accent colour
style.subtitle = "My mod";
style.open_keys = "KEY_F6, PAD_RB+PAD_DOWN";   // optional: your own open / close binding
g6::Menu menu(api, "Trainer", style);
```

`menu.section("Weapons")` adds a heading between rows; up and down skip it. Sections work in both themes.

**Controller.** Every menu works with an Xbox controller: the D-pad or the left stick moves and changes values,
A selects, B goes back. The native theme's hints follow the device used last: keyboard keys after a key, Xbox
buttons after a pad button.

**Button glyphs.** `menu.load_glyphs(folder)` (call it in `g6_plugin_load`) gives the hints real button pictures:
Kenney's *Input Prompts*, which are public domain (CC0) and vendored in `sdk/third_party/kenney_input_prompts/`
(source, commit and checksums in its `G6_VENDOR.txt`). Copy its `xbox\*.png` and `keyboard\*.png` into one folder
next to your plugin and pass that folder. Any PNGs with the same names work: the Mods menu prefers the Xbox
controller icons from Figma (`sdk/third_party/xbox_controller_icons/README.md`, made locally with
`tools/glyphs/slice_xbox_sheet.py`, not committed) and keeps Kenney's for the keyboard. Without glyphs the hints
fall back to drawn badges and key names. The game's
own glyphs (in its `input_icons` Scaleform movie) are not used: they are the game's art and cannot ship with the SDK.

`gta6mod/draw_png.hpp` is the loader behind it, usable for any image: `g6::draw::load_png(path, pixels)` decodes a
PNG, JPEG or BMP with Windows Imaging Component (do it at plugin load, not on a game thread), and
`g6::draw::image(draw, pixels)` makes the game image in your tick.

![Controller hints](images/mod_menu_controller.png)

The native theme, `section`, `open_keys`, glyphs and `draw_png.hpp` are C++ only for now (`gta6mod/menu.hpp`); the Python and Luau menus
have the classic look.

**Preview offline.** `g6_mock_draw_save_bmp(path, background, under)` in the C mock saves the last frame's
drawing as a 1920 × 1080 picture, with the real text pixels, so a menu's look can be checked without the game.
`runtime/loader/tests/ui/modmenu_mock_test.exe <g6modmenu.dll> <g6settingsdemo.dll> <folder>` writes the pictures
on this page.

## Limits and rules

- **Budget.** The game's draw list holds 400 entries per frame, shared with the game's own scripts (they use very
  few: 9 rect and sprite call sites in all 746 script programs). Plugins together get `[draw] max_items` (default 200, at most
  380). Each rect, text or image is one entry.
- **Text images.** Each different text (or colour, size, font) becomes an image the first time it is drawn, and is
  reused while you keep drawing it. Text not drawn for about 2 seconds is freed. Changing text every frame (a
  timer with milliseconds) makes a new image every frame: it works, but round such values.
- **Images** you make stay until the `Image` is destroyed (or your plugin unloads). Freeing waits a few frames,
  because the game may still be drawing them. Up to 4096 × 4096 pixels each, 1024 images in all.
- **Threads.** Draw from your script tick. `text_size` works anywhere.
- **Resolution.** Text is drawn at the game's real pixel size, so it stays sharp at 4K.

`[draw]` in `gta6mod_runtime.ini`: `enabled=1`, `max_items=200`.

**Two things called "draw".** `gta6mod.game.draw` (Python) and `game.draw` (Luau) are the older thin wrappers of
the raw natives (`_DRAW_RECT`: centre point, units 0..1 of the screen, no text). This page's layer is
`gta6mod/draw.hpp`, `gta6mod.draw` and `@gta6/draw`: the 1920 × 1080 canvas, top-left corners, text and images. Use
the latter unless you need the raw native.

## Offline testing

The C mock (`gta6mod_mock.dll`) runs the same draw engine and real text rendering, and records what the game would
be asked to draw. After each `g6_mock_step`, `g6_mock_draw_transcript()` returns one line per entry, in canvas units:

```
rect 80.0 80.0 480.0 84.0 #2F6FB0FF
text "Test Trainer" 233.5 95.0 173.0 46.0
rect 80.0 202.0 480.0 42.0 #F0F0F0EB
text "God mode" 96.0 208.0 90.0 27.0
text "Off" 516.0 208.0 28.0 27.0
```

`g6_mock_draw_screen(w, h)` sets the simulated resolution. `sdk/tests/c/menu_mock_test.cpp` drives a whole menu
with scripted keys (`g6_mock_input_set_key`) and checks the transcript.

Tests: `tests/c/draw_engine_test.c` (the engine and text, built as C and C++), `tests/c/menu_mock_test.cpp`,
the loader self-test (`draw` checks, and with the dump: the anchors and pinned bytes on the real exe).

## How it works

Evidence: `findings/phase5/41_native_draw.md`. In short:

- The game keeps a **script draw list** (`0x1492c76f0`, 400 entries, one list being filled while the render thread
  draws the other). `_DRAW_RECT` and the sprite natives all add entries through one function,
  `script.draw.queue_sprite` (`0x143c34710`), which takes a texture pointer, the centre and size in screen units
  and a rotation in radians.
- The runtime makes textures with the game's own texture factory, `gfx.texture.create` (`0x14034beb0`). It uses
  exactly the arguments the game uses for its boot splash and its 1 × 1 textures, so the game itself lays the pixels
  out for the GPU.
- Text is rendered on the CPU with Windows GDI (antialiased, no ClearType), then becomes such a texture.
- Every game call runs on the script thread inside the runtime's tick, under the same lock the draw natives take,
  inside an exception guard. A fault turns the layer off for the session and is logged once.

The shared logic is `runtime/src/g6_draw_engine.h` (canvas, budget, images, text cache) and
`runtime/src/g6_text_raster.h` (GDI), used by both the runtime (`runtime/loader/src/draw.cpp`) and the mock.

## Not yet known

None of this has run in game. The first live check:

1. `[runtime] mode=full`, `[draw] enabled=1`. The log should say `draw: engine checks passed` and `draw: active`.
2. Copy `build\drawprobe\g6drawprobe.dll` into `plugins\`. It draws a test card with the raw `_DRAW_RECT` native:
   a red box in the centre, coloured squares in the corners, a magenta bar at 45°, a see-through cyan box, and an
   orange bar that steps through draw orders 0..11 (the log says which).
3. Then `build\nativemenu\g6nativemenu.dll`: press F4.

What the live check settles:

| Question | Why it is open |
|---|---|
| Does a texture made on the script thread draw? | the engine's own calls seen make textures at load time |
| Is the tint multiplied with the image? | the sprite shader was not read; text has its colour baked into its pixels, so text does not depend on it |
| Straight or premultiplied alpha? | the blend state of the list was not read; we pass straight alpha |
| Which `layer` values draw above the HUD? | the order table `0x146536c84` was not mapped to passes |
| Is `gfx.screen.resolution` the render size? | catalogue anchor, medium confidence; implausible values fall back to 1920 × 1080 |
| What is the first `_DRAW_RECT` argument? | an index into an 8-entry table at `0x14ab42e40`; -1 means a plain rectangle (we always pass that) |
