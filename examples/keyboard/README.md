# Keyboard (C++ plugin)

LarpCity's keyboard-to-controller mapping rebuilt as a mod, **only** on the gta6mod SDK: the input layer (`key_down`
with key taps, `pad_state`, `inject_set`, the host keymap hold of input ABI 1.2), the vehicle-state reader, the mod
settings, and one observed native (`IS_CINEMATIC_CAM_RENDERING`). No offsets, no hooks, no LarpCity code.

**Status: verified offline only** (unit tests and the mock). Nothing here has run in the game or against a real
LarpCity. The ramps and the two-tick press hold are uncalibrated.

How it works: while LarpCity's input page has extension 2 (`docs/larp_input_page_v2.md`), the mod holds the host
keymap, so LarpCity builds its stand-in pad from the mouse only, and the mod injects what the keys press. Without
extension 2 the mod does nothing and LarpCity keeps mapping the keyboard itself (injecting then would press every key
twice). The rules and their sources are in `docs/sdk_needs_keyboard_mod.md`.

## Build and deploy

```
sdk\examples\keyboard\build.cmd test      (also run by sdk\runtime\loader\build.cmd [test])
```

The package to deploy is `sdk\runtime\loader\build\packages\keyboard\` (`mod.json`, `settings.json`,
`bin\keyboard.dll`): copy the folder to `<runtime folder>\packages\keyboard\`. LarpCity needs `LARP_TRAINER=1` and
a build with page extension 2 (`dexnom-larp` branch `merge/keyboard-mod`).

| file | what |
|---|---|
| `src/kb_map.*` | the key-to-pad map (LarpCity's `eval_buttons`, driving and flight overrides, I/J/K/L, walk), ramps, press hold (pure) |
| `src/kb_config.*` | settings -> layout, the built-in defaults (= `settings.json`, Classic PC) (pure) |
| `src/kb_settings_g6.hpp` | `SettingsSource` over `g6::Settings` |
| `src/keyboard.cpp` | the plugin: SDK glue only |
| `tests/` | `kb_unit_test` (LarpCity's own test cases, keys only; settings; ramps), `kb_mock_test` (the plugin on the mock page) |
| `package/` | `mod.json`, `settings.json` |

## Default controls (LarpCity's Classic PC profile)

| key | on foot | at the wheel (`keyboard_driving`) | pilot seat (`flight_keys`) |
|---|---|---|---|
| W / S | left stick up / down | RT gas / LT brake | RT throttle up / LT down |
| A / D | left stick left / right | steer | X yaw left / B yaw right |
| Space | A (jump) | A (handbrake) | RB (fire) |
| Shift / Ctrl (either side) | LS (sprint) / B (crouch) | lean forward / back (left stick y) | LS / B |
| F, E | Y | Y | Y |
| Q | RB (cover) | D-pad Left (radio, vehicle menu) | RB |
| G | walk (stick x 0.4) | LS (horn) | LS (landing gear) |
| H | - | X (headlights) | - |
| Tab, C, CapsLock | LB, RS, LS + RS | same | same |
| B, Z, X | X (melee), LT, RT | same | same |
| Esc / P, V / M, Enter, Backspace | Menu, View, A, B | same | same |
| arrows, T, 1-4 | D-pad (T up; 1 up, 2 down, 3 left, 4 right) | same | same |
| I / J / K / L | right stick (unit circle) | same | pitch / roll (Num8/4/5/6 too); Num+ Num- Num7 Num9 Num0 |
| F5 | toggles on-foot keys in any seat | | |

Every row is a setting (`settings.json`): button rows are `keybind` settings where the key presses the Xbox button
(the button half is the *output*), the stick and context keys are `key` settings, plus `enabled`, `pad_priority`,
`keyboard_driving`, `flight_keys`, `walk_scale`, `steer_ramp_ms`, `pedal_ramp_ms`. Shift, Ctrl and Alt bind both sides.

## Stays in LarpCity

The mouse (look, buttons, wheel, puzzle drag with R / Mouse4 / Mouse5, Alt under the direct camera, flight mouse,
map clicks), LarpCity's hotkeys (F5 for its mouse, F6, F8, F9, F10, `[` `]`), the F10 overlay, and the key-cap
prompts. **The prompts read `controls.ini`, not this mod's settings**: keep both the same or the prompts show other
keys. LarpCity's `keyboard_driving` still decides what the mouse buttons do at the wheel (LMB = RB): keep it equal
to this mod's setting.

## Differences from LarpCity

- Up to one game frame more latency: the mod reads the keys once per script tick; LarpCity merged at its 8 ms poll.
- The injected pad goes to host slot 0 (or LarpCity's stand-in device when slot 0 is empty); LarpCity pressed
  every connected pad.
- I/J/K/L and the flight keys win over the mouse on the same axis while non-zero (LarpCity let the mouse win the
  right stick, and took the stronger of the two for flight mouse).
- `IS_CINEMATIC_CAM_RENDERING` may not cover every non-gameplay camera LarpCity counts as cinematic.
- A press of one tick is held two ticks (the inject block is not latched like LarpCity's own taps).

## Live checks, in order

1. With LarpCity `merge/keyboard-mod` and `LARP_TRAINER=1`: `play.log` shows the claim heartbeat live; keys stop
   pressing twice; W/A/S/D, Space, Shift, F/E, Tab, Q, the arrows and 1-4 do what the table says on foot.
2. The mouse still looks, fires and drags; F10 opens LarpCity's overlay and the title gets no key input meanwhile.
3. At the wheel of a car and a bike: gas, brake, steer, lean, handbrake, horn, radio, headlights; the cinematic camera
   (does `IS_CINEMATIC_CAM_RENDERING` turn on there?).
4. Pilot seat of a plane and a helicopter.
5. A quick tap of Space jumps once; menus (the pause menu, the phone) take arrow and Enter taps.
6. Alt-tab, the overlay menu, g6modmenu: no keys reach the title while a menu has the input; the keyboard comes back.
7. Kill the runtime (or set `enabled` off): LarpCity maps the keyboard again within a second.
8. A controller pressed: the keys stop for 300 ms; feel of the added latency.
