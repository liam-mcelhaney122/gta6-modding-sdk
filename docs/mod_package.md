# Mod package format, version 1

Status (2026-12-08): the **settings API is built** (host API 0.8, section 6; offline-tested only). Package
*loading* is not: the runtime still loads plugins from `plugins\*.dll`, the Luau host still loads
`mods/luau/*/init.luau`, and g6loader still lists loose files (`tools/g6loader/README.md`). What is left is listed at
the end, under "Not built yet".

Machine-checkable rules: [`sdk/schemas/mod.schema.json`](../schemas/mod.schema.json) and
[`sdk/schemas/settings.schema.json`](../schemas/settings.schema.json) (JSON Schema 2020-12). Example:
[`sdk/examples/manual_transmission/package/`](../examples/manual_transmission/package/).

## 1. What a package is

A package is one folder. The folder name is the mod's `id`. Everything the mod needs is inside it.

```
manual_transmission/              folder name == mod.json "id"
  mod.json                        required: who the mod is, what it needs, what to load
  settings.json                   optional: the settings the mod offers, with defaults (author writes it)
  settings.user.json              never shipped: the player's changed values (g6loader writes it)
  .disabled                       never shipped: empty file; present = mod is off
  README.md                       optional: shown by g6loader
  icon.png                        optional: square PNG, 256x256 or smaller
  bin/manual_transmission.dll     a component of type "plugin"
  luau/init.luau                  a component of type "luau" (plus its other .luau files)
  python/main.py                  a component of type "python"
  content/...                     a component of type "content" (file overlay)
  ui_content/**/*.zmt             a component of type "ui_content"
  assets/assets.json + replace/ add/   a component of type "assets" (textures, script programs; sdk/docs/assets.md)
```

Only `mod.json` is required. The folder names under it (`bin`, `luau`, ...) are a convention; `mod.json` gives the
real paths.

### To ship it

A release is a zip of the folder's contents, named `<id>-<version>.g6mod`. `mod.json` sits at the zip root (not
inside a subfolder). The zip must not contain `settings.user.json` or `.disabled`.

### Where it is installed

`<runtime folder>\packages\<id>\` (the runtime folder is the one holding `gta6mod_runtime.dll`).

Install and update rules for g6loader:

- Unpack to a temp folder inside `packages\`, check it (section 5), then swap it in. A failed check changes nothing.
- An update replaces every file except `settings.user.json` and `.disabled`, which are kept.
- Two packages with the same `id` cannot be installed. A different `id` in the zip than the folder means refuse.
- Zip entries with `..`, absolute paths, drive letters or links are refused.

## 2. `mod.json`

```json
{
  "format": 1,
  "id": "manual_transmission",
  "name": "Manual Transmission",
  "version": "0.1.0",
  "authors": ["VXNQR"],
  "description": "Forza-style manual gearbox with optional clutch.",
  "license": "MIT",
  "homepage": "",

  "game": { "builds": ["1.0.2.1"] },
  "requires": {
    "api": { "major": 0, "minor": 4 },
    "hosts": [],
    "mods": []
  },

  "components": [
    { "type": "plugin", "path": "bin/manual_transmission.dll" }
  ],

  "load": { "after": [], "before": [] },
  "conflicts": []
}
```

| field | required | meaning |
|---|---|---|
| `format` | yes | Always `1` for this spec. A loader refuses a format it does not know. |
| `id` | yes | `^[a-z0-9][a-z0-9_-]{1,47}$`. Never changes between versions. Same as the folder name. |
| `name` | yes | Shown to players. 1 to 64 characters. |
| `version` | yes | Semantic version `MAJOR.MINOR.PATCH`, optional `-pre` part. |
| `authors` | yes | One or more names. |
| `description` | no | One or two sentences, up to 300 characters. |
| `license`, `homepage` | no | Free text / URL. |
| `game.builds` | yes | Exact game versions the mod was tested on, as `g6_build_info.game_version` reports them (`"1.0.2.1"`). No wildcards. A build not in the list: the mod is not loaded, and g6loader says why. |
| `requires.api` | yes | The `G6_API_VERSION_MAJOR`/`MINOR` the mod was built against. Loads when the runtime's major is equal and its minor is the same or higher. |
| `requires.hosts` | no | Language hosts needed: `"luau"`, `"python"`. Filled in automatically by the loader from `components` too; listing them is for clarity. |
| `requires.mods` | no | `[{ "id": "...", "version": ">=1.2.0" }]`. Range forms: `=x.y.z`, `>=x.y.z`, `>=x.y.z <a.b.c`. A missing or disabled dependency: the mod is not loaded. |
| `components` | yes | What to load, at least one entry (section 3). |
| `load.after`, `load.before` | no | Mod ids. Order hints only; an id that is not installed is ignored. |
| `conflicts` | no | Mod ids that must not be on together. When both are enabled, neither loads and g6loader says so. |

Unknown top-level fields are refused (a typo must not pass silently). Extra data for tools goes under `"x"`, an
object nobody checks: `"x": { "mytool": { ... } }`.

## 3. Components

Every `path` is relative to the package folder, uses `/`, and must stay inside it.

| `type` | `path` points at | loaded by | extra fields |
|---|---|---|---|
| `plugin` | a `.dll` exporting `g6_plugin_query` and `g6_plugin_load` | the runtime, `mode=full` | none |
| `luau` | the entry `.luau` file; its folder is the module root for `require` | `g6_luau.dll` | none |
| `python` | the entry `.py` file; its folder is added to the module path | `g6_python.dll` | none |
| `content` | a folder that mirrors a mount point | the runtime's vfs overlay (`[vfs] mode=overlay`) | `mount`: an existing mount point, e.g. `"platform:/"` |
| `ui_content` | a folder of `.zmt` files laid out as `data/ui/ui_content/**` | the runtime (`[ui] content_overrides=1`) | none |
| `assets` | a folder with `assets.json` and the built `replace/txd/*.#td`, `add/txd/*.#td`, `replace/script/*.#script`, `add/script/*.#script` (`sdk/docs/assets.md`) | the runtime (`[assets] replace=1`, `add_new=1`, `scripts=1`, `scripts_add=1`) | none |

Not allowed in a package: plain native `.dll`/`.asi` mods that LarpCity loads itself. Those are not SDK mods
(`mods_built_only_on_sdk` rule); they stay loose files as today.

A plugin's `g6_plugin_info.name` should equal the package `id`, and `g6_plugin_info.version` the package
`version`. The loader logs a warning when they differ; it does not refuse.

## 4. Settings

There are three files, each with one owner:

| file | written by | content |
|---|---|---|
| `settings.json` | the mod author | which settings exist: type, limits, default, label |
| `settings.user.json` | g6loader (or the in-game menu) | only the values the player changed |
| (memory) | the runtime | the effective values handed to the mod |

Effective value of a key = the player's value if it is present **and valid**, else the default. A player value
that fails the check (wrong type, out of range, an option that no longer exists) is dropped, logged once, and
removed the next time the file is written. Values for keys that no longer exist are dropped the same way. So a mod
update can change limits or remove settings without breaking anyone's file.

### 4.1 `settings.json`

```json
{
  "format": 1,
  "groups": [
    { "id": "gearbox", "label": "Gearbox" },
    { "id": "keys", "label": "Keys" }
  ],
  "settings": [
    {
      "key": "mode",
      "type": "enum",
      "label": "Gearbox mode",
      "description": "Automatic, manual, or manual with a clutch you press yourself.",
      "group": "gearbox",
      "default": "manual",
      "options": [
        { "value": "auto", "label": "Automatic" },
        { "value": "manual", "label": "Manual" },
        { "value": "manual_clutch", "label": "Manual with clutch" }
      ]
    },
    {
      "key": "shift_time_ms",
      "type": "int",
      "label": "Shift time",
      "group": "gearbox",
      "default": 180, "min": 50, "max": 600, "step": 10, "unit": "ms"
    },
    {
      "key": "clutch_key",
      "type": "key",
      "label": "Clutch",
      "group": "keys",
      "default": "LSHIFT",
      "visible_if": { "key": "mode", "equals": "manual_clutch" }
    }
  ]
}
```

Fields of one setting:

| field | required | meaning |
|---|---|---|
| `key` | yes | `^[a-z][a-z0-9_]{0,47}$`, unique in the file. Never reuse a key for a different meaning; add a new key instead. |
| `type` | yes | One of the types below. |
| `label` | yes | Short text shown beside the control, up to 48 characters. |
| `description` | no | Help text, up to 300 characters. |
| `group` | no | A `groups[].id`. Settings without a group come first. Order in the file is the display order. |
| `default` | yes | Must itself pass the type's check. |
| `apply` | no | `"live"` (default): the mod gets a change event and uses the new value at once. `"restart"`: used at the next game start; g6loader marks it so. |
| `visible_if` | no | `{ "key": "<other key>", "equals": <value> }` or `{ "key": ..., "in": [ ... ] }`. Display only: a hidden setting still has its value. The other key must be a `bool` or `enum` setting in the same file. |

Types:

| `type` | JSON value | extra fields | check |
|---|---|---|---|
| `bool` | `true` / `false` | none | is a boolean |
| `int` | integer | `min`, `max` (both required), `step` (default 1), `unit` | whole number, signed 32-bit, `min <= v <= max`, `(v - min) % step == 0` |
| `float` | number | `min`, `max` (both required), `step` (display only), `unit`, `decimals` (display, 0-6) | finite, `min <= v <= max` |
| `enum` | string | `options`: 2 to 64 `{ "value", "label" }`, values unique, `^[a-z0-9_]{1,32}$` | one of the option values |
| `string` | string | `max_length` (required, 1-1024), `pattern` (optional regex) | valid UTF-8, no control characters, length in code points `<= max_length`, matches `pattern` |
| `key` | string | `allow_none` (default false) | a key name from section 4.3, or `"NONE"` when `allow_none` |
| `color` | string | `alpha` (default false) | `#RRGGBB`, or `#RRGGBBAA` when `alpha`; hex, upper or lower case |
| `keybind` | object `{ "key": "E", "button": "B" }` | `allow_none` (default false) | `key`: a key name from section 4.3 or `"NONE"`; `button`: an Xbox button name from section 4.4 or `"NONE"`; a missing half is `NONE`; both halves `NONE` only when `allow_none` |

Limits: at most 256 settings and 32 groups per file. `settings.json` larger than 256 KB is refused.

### 4.2 `settings.user.json`

```json
{
  "format": 1,
  "mod_version": "0.1.0",
  "values": {
    "mode": "manual_clutch",
    "shift_time_ms": 120
  }
}
```

- Only changed values are written. A value equal to the default is removed, so a later default change reaches the
  player.
- `mod_version` is the version that wrote the file. It is for the log only; values are checked against the current
  `settings.json` whatever it says.
- Written as UTF-8 without BOM, through a temp file and a rename, so a crash never leaves half a file.
- A file that is not valid JSON is renamed to `settings.user.json.bad` and the defaults are used. It is never
  silently overwritten.

### 4.3 Key names (type `key`)

Keyboard and mouse only in format 1. Names are upper case and map to Windows virtual-key codes:

- `A`-`Z`, `0`-`9`, `F1`-`F24`
- `NUMPAD0`-`NUMPAD9`, `MULTIPLY`, `ADD`, `SUBTRACT`, `DECIMAL`, `DIVIDE`
- `LSHIFT`, `RSHIFT`, `LCTRL`, `RCTRL`, `LALT`, `RALT`
- `SPACE`, `ENTER`, `TAB`, `BACKSPACE`, `ESCAPE`, `CAPSLOCK`
- `UP`, `DOWN`, `LEFT`, `RIGHT`, `INSERT`, `DELETE`, `HOME`, `END`, `PAGEUP`, `PAGEDOWN`
- `OEM_1`-`OEM_8`, `OEM_PLUS`, `OEM_MINUS`, `OEM_COMMA`, `OEM_PERIOD`, `OEM_102`
- `MOUSE1`-`MOUSE5`
- `VK_xx`: any other virtual key as two hex digits, e.g. `VK_BA`

Whether LarpCity's `controls.ini` uses these same names is not checked yet; if it differs, this list follows
`controls.ini` in format 2.

### 4.4 Key binds (type `keybind`) and Xbox button names

A `keybind` setting is one control of the mod with two halves: a keyboard key and an Xbox button. Either half can
be `NONE`. Use it wherever the player should be able to use the keyboard or a controller (added 2026-12-08, settings
ABI 1.1; type `key` stays for keyboard-only settings).

```json
{ "key": "shift_up", "type": "keybind", "label": "Shift up", "group": "controls",
  "default": { "key": "E", "button": "B" } }
```

Button names: `A`, `B`, `X`, `Y`, `LB`, `RB`, `LT`, `RT`, `LS`, `RS` (stick clicks), `BACK` (View), `START` (Menu),
`DPAD_UP`, `DPAD_DOWN`, `DPAD_LEFT`, `DPAD_RIGHT`. One button per bind; chords and stick directions are not part of
format 1 (a mod can still offer them through `gta6mod_input.ini`).

- In `settings.user.json` the value is the same object: `"shift_up": { "key": "R", "button": "Y" }`.
- As text (`get_text` / `set_text`): `"<key>/<button>"`, for example `E/B`, `NONE/RB`, `LSHIFT/NONE`.
- In C: `get_keybind(s, key, &vk, &button)` / `set_keybind(s, key, vk, button)`. `vk` is a Windows virtual-key code
  (0 = none); `button` is one `G6_PAD_*` button bit, `G6_KEYBIND_LT` / `G6_KEYBIND_RT` for a trigger, or 0.
- In C++: `g6::KeyBind b = cfg.get_keybind("shift_up", { 'E', G6_PAD_B });` and `g6::binding_text(b)` gives the
  input layer's binding text (`"KEY_0x45, PAD_B"`) for `action_register` / `action_rebind`, so one input action
  follows the setting:

```cpp
static void G6_CALL on_setting(g6_settings, const char* key, void*) {
    if (!std::strcmp(key, "shift_up"))
        g_in->action_rebind(g_shift_up, g6::binding_text(g_cfg.get_keybind("shift_up", { 'E', G6_PAD_B })).c_str());
}
```

- In the Mods menu a keybind is a page with a "Key" row and an "Xbox button" row (select one, then press the new
  key or button) and rows to clear a half.

## 5. Checks before a mod loads

The loader (g6loader at install, the runtime at start) refuses the package, and says which check failed, when:

1. `mod.json` is missing, not UTF-8 JSON, larger than 64 KB, or fails `mod.schema.json`.
2. The folder name is not the `id`.
3. A component `path` leaves the folder, does not exist, or has the wrong extension for its type.
4. `settings.json` exists and fails `settings.schema.json`, or a `default` fails its own check, or keys repeat,
   or a `group`/`visible_if` names something that does not exist.
5. The game build is not in `game.builds`, or the API major differs, or the runtime minor is lower than asked.
6. A required host is not installed, a required mod is missing, disabled or out of range, or a conflict is on.
7. `load.after`/`load.before` form a cycle: every mod in the cycle is refused.

Load order: dependencies first, then `after`/`before`, then `id` in byte order. The same input gives the same order
every time.

## 6. How a mod reads its settings (host API 0.8)

Built 2026-12-08 and tested offline only (gap G-125). The C table is `g6_settings_api` in
[`gta6mod.h`](../include/gta6mod/gta6mod.h); C++ plugins can use [`gta6mod/settings.hpp`](../include/gta6mod/settings.hpp).
The implementation is `sdk/runtime/src/settings_core.cpp`, linked into `gta6mod_runtime.dll`.

```cpp
#include "gta6mod/settings.hpp"

static g6::Settings g_cfg;
static void G6_CALL on_setting(g6_settings, const char* key, void*) { /* script thread: natives work here */ }

g6_status G6_CALL g6_plugin_load(const g6_host_api* api) {
    g_cfg = g6::Settings::open_self(api);              // finds the package from this DLL's path
    int shift_ms = g_cfg.get_int("shift_time_ms", 180); // the fallback is used when settings are missing
    g_cfg.subscribe(on_setting, nullptr);
    ...
}
```

**Finding the package.** `open_self(address)` takes any address inside the plugin DLL:
1. It looks in the DLL's folder and the two folders above it for a `mod.json` that lists this exact DLL as a
   `plugin` component. That folder is the package.
2. If none is found, a loose plugin `plugins\name.dll` uses `plugins\name\` (holding `settings.json`, and
   optionally `mod.json`).
3. If neither exists, it returns `G6_E_NOT_FOUND`.

`open_dir(folder)` opens a folder directly. Language hosts and menus use it. Opening the same folder twice gives the
same handle, so a menu and the mod share one set of values. Handles and every string the table returns are valid
until the process ends.

**What the runtime does at start (`mode=full`).**
- Opens every `packages\<folder>` that has `settings.json` or `mod.json`, skipping folders with `.disabled`.
- Opens each loaded plugin's package.
- Registers the `runtime.settings` script, which delivers change events.

So `package_count()` / `package_at()` list everything a menu can show.

**Reading and writing.**
- `get_bool/int/float/key/color/keybind` are typed. `get_text` gives any type as text.
- `set_*` and `set_text` check the value against `settings.json` and return `G6_E_INVALID_ARG` on a bad value.
  They change memory only.
- `save()` writes `settings.user.json`, keeping only values that differ from the default.
- `reset(key)` or `reset(NULL)` goes back to the defaults.
- A wrong type (`get_int` on a `bool`) is `G6_E_INVALID_ARG`; an unknown key is `G6_E_NOT_FOUND`.

**Change events.**
- `subscribe()` callbacks run on the game script thread, inside a script fiber, at the next tick after a change.
- They fire once per changed key, and only for `apply: "live"` settings.
- A `restart` setting stores its new value (get returns it) and sets `G6_SETTINGS_RESTART_NEEDED`, so read
  those once at load.
- The runtime drops a plugin's subscriptions when it unloads the plugin.
- `info().revision` counts every change, for mods that would rather poll.

**For a menu.**
- Walk `package_at`, then `info` and `describe` for each setting.
- `option` gives enum choices, `group` gives group labels, and `is_visible` evaluates `visible_if` on the
  current values.
- Write with `set_text` or the typed setters, then `save`.
- Every call works from any thread (one lock inside), so the render thread can use it directly.

**Not a privacy boundary.** Any code in the process can open any package's settings (a menu has to). The key
lookup is per handle, so a mod using `open_self` only sees its own.

**Other notes.**
- A `pattern` is an ECMAScript regular expression, matched with search semantics (not anchored; write `^...$`),
  over the UTF-8 bytes.
- The C mock (`gta6mod_mock.dll`) has the same settings core when it is built with `G6_MOCK_SETTINGS` (every
  build script here does; `runtime/src/mock_settings.cpp`): a plugin tested offline opens its package with
  `open_self` and gets its change events at the start of `g6_mock_step`. A mock built from `mock_backend.c` alone
  returns NULL from `g6_settings_get()`, and `g6::Settings` falls back to the defaults given in code.
- The in-game Mods menu (`g6modmenu.dll`, [`mod_menu.md`](mod_menu.md)) is the first menu on this table.
- Python and Luau bindings do not exist yet.

## 7. Not built yet

| piece | where | what |
|---|---|---|
| Package load order | runtime `src/runtime.cpp` | Built 2026-12-08: after `plugins\*.dll`, the runtime loads the `plugin` components of every enabled `packages\<mod>\mod.json`, in folder-name order, skipping a package that asks for a newer host API and a path that leaves its package folder. Not built: the dependency / `after` / `before` order of section 5, the `game.builds` check, other component types |
| Host packages | `g6_luau.dll`, `g6_python.dll` | take entry paths from the runtime instead of only their fixed folders; settings bindings |
| Mock settings | `runtime/src/mock_backend.c` | link `settings_core.cpp` into the mock so plugin tests can use settings |
| g6loader | `tools/g6loader` | install `.g6mod`, list packages, settings page built from `settings.json`, write `settings.user.json` |
| Validator | `sdk/python` | `python -m gta6mod.package check <folder>` for authors, using the two schemas |
| Key names | section 4.3 | compare with LarpCity `controls.ini` |
