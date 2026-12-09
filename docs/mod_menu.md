# The Mods menu and settings.json

The Mods menu (`g6modmenu.dll`) is an in-game menu that lists every mod with a `settings.json` and lets the player
change its settings. It is drawn by the game itself, in the native theme (`draw.md`), and works with keyboard or
Xbox controller.

![Mods menu: a mod's page](images/mod_menu_settings_demo.png)

The manual transmission example package (`sdk/examples/manual_transmission/package`), shown from its `settings.json`:

![Mods menu: the manual transmission package](images/mod_menu_manual_transmission.png)

Status: built and tested offline on the mock runtime (`modmenu_mock_test`: 57 checks); **not yet run in the game**.
Since 2026-12-08 the menu holds no settings file of its own: it lists the packages of the settings API
(`g6_settings_api`, host API 0.8) and reads and writes their values through it.

## For players

1. Put `g6modmenu.dll` and its `g6modmenu\glyphs\` folder in the runtime's `plugins\` folder (with
   `[runtime] mode=full`).
2. In game press **F5**, or hold **RB** and press **D-pad right**.

| | Keyboard | Xbox controller |
|---|---|---|
| Open / close | F5 | RB + D-pad right |
| Move | Up / Down (Num8 / Num2) | D-pad, left stick |
| Change a value | Left / Right (Num4 / Num6) | D-pad, left stick |
| Select / open a page | Enter (Num5) | A |
| Back / close | Backspace (Num0) | B |

Rebind them in `gta6mod_input.ini` under `menu.mods.*`.

The hints under the menu show keyboard keys or Xbox buttons, whichever you used last. Their pictures come from
`plugins\g6modmenu\glyphs\`, which `build_ui.cmd` fills in `build\g6modmenu\glyphs\`: keyboard keys from
Kenney's CC0 *Input Prompts*, controller buttons from the Figma "Xbox controller icons" set when you made them
locally (`sdk/third_party/xbox_controller_icons/README.md`), else Kenney's. Copy that folder along with the DLL.
Without it the hints are plain text.

A change reaches the mod at once (the mod's change callback runs on the next tick). It is saved to the mod's
`settings.user.json` 0.4 seconds after the last change, and when the menu closes. "Reset to defaults" at the bottom
of a mod's page puts every setting back to its default. A mod whose `settings.json` fails its check is not listed;
the runtime's log says what is wrong with it.

## For mod authors

The menu shows every mod package the runtime's settings API knows: each `packages\<mod>\` folder and the package
of each loaded plugin. The file formats (`mod.json`, `settings.json`, `settings.user.json`) and the API a mod reads
its values with are in [`mod_package.md`](mod_package.md), sections 4 and 6. A mod does nothing for the menu beyond
shipping its `settings.json`:

```
packages\
  manual_transmission\
    mod.json               id, name, version, the plugin DLL
    settings.json          what the settings are (the mod author's file)
    settings.user.json     the player's values (written by the runtime when the menu saves)
    bin\manual_transmission.dll
plugins\
  g6modmenu.dll            the menu
  my_loose_mod.dll         a loose plugin keeps its package files in plugins\my_loose_mod\
  my_loose_mod\settings.json
```

How each setting type is shown:

| `type` | Row |
|---|---|
| `bool` | a check box |
| `int` | a whole number and a bar (`min`, `max`, `step`); the `unit` is added to the label |
| `float` | a number and a bar; steps of `step` (a twentieth of the range when there is none), shown with `decimals` digits |
| `enum` | one of the option labels, Left / Right cycles |
| `key` | the key's name; Select, then press the new key (Esc cancels; Delete sets no key when `allow_none`) |
| `color` | opens a page of Red, Green, Blue (and Opacity with `alpha`) sliders in steps of 5 |
| `keybind` | opens a page with "Key" and "Xbox button": select one, then press the new key or button (Esc cancels; a button capture also ends by itself after 8 seconds); "No key" / "No Xbox button" clear a half |
| `string` | shown only: this menu has no text entry (edit `settings.user.json`, or use 8Ball when it reads settings) |

Group labels are the headings. A setting whose `visible_if` is false is left out. A setting marked
`"apply": "restart"` shows "Restart the game to apply every change" once it was changed. The page name is the
package's `name` from `mod.json`.

In the mod, read values with `g6::Settings` (`gta6mod/settings.hpp`) and subscribe to changes:

```cpp
g_cfg = g6::Settings::open_self(api);            // in g6_plugin_load
int ms = g_cfg.get_int("shift_time_ms", 180);
g_cfg.subscribe(on_setting, nullptr);            // script thread, the tick after the menu changed a value
```

Limits: 64 mods, 256 settings per mod.

## The settings demo

`g6settingsdemo.dll` is a small test mod, a loose plugin. On its first load it writes `plugins\g6settingsdemo\mod.json`
and `settings.json` (a toggle, a choice, a size, an accent colour, a game-time toggle, a line count and a hide / show
key), opens them with `g6::Settings::open_self`, and draws a small panel that follows them. Open the Mods menu, pick
"Settings Demo" and change something: the panel changes on the next tick.

## Files

| File | What |
|---|---|
| `runtime/loader/plugins/g6modmenu/g6modmenu.cpp` | the Mods menu |
| `runtime/loader/plugins/g6settingsdemo/g6settingsdemo.cpp` | the test mod |
| `runtime/loader/plugins/common/g6_module_path.hpp` | where a plugin DLL lives (glyph folder, the demo's first-run files) |
| `runtime/src/settings_core.cpp`, `mock_settings.cpp` | the settings API itself, and its link into `gta6mod_mock.dll` |
| `runtime/loader/tests/ui/modmenu_mock_test.cpp` | the end-to-end test: the demo and the manual transmission package through the menu, key capture, the colour page, keyboard and controller passes, saved files, previews |

Build: `runtime\loader\build_ui.cmd` builds both DLLs into `build\g6modmenu\` and `build\g6settingsdemo\`;
`build_ui.cmd test` and `build.cmd test` also run `modmenu_mock_test`.
