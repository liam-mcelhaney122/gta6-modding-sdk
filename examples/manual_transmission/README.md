# Manual transmission (C++ plugin)

Forza-Horizon-style shifting for GTA VI, built **only** on the gta6mod SDK: the input layer (actions, claims, the
input modal), the vehicle-state readers, the drivetrain targets, the HUD drawing table, the mod settings, and four
observed natives (`PLAYER_PED_ID_0EE0`, `GET_VEHICLE_PED_IS_USING`, `GET_ENTITY_SPEED`, `SET_CONTROL_SHAKE`). No
offsets, no hooks of its own.

**Status: verified offline only** (unit tests and the mock world). Nothing here has run in the game; the drivetrain
ships disabled (`[drivetrain] enable=0`). Every timing and threshold below is uncalibrated.

## Build and deploy

```
sdk\examples\manual_transmission\build.cmd test      (also run by sdk\runtime\loader\build.cmd [test])
```

The package to deploy is `sdk\runtime\loader\build\packages\manual_transmission\` (`mod.json`, `settings.json`,
`bin\manual_transmission.dll`): copy the folder to `<runtime folder>\packages\manual_transmission\`.

| file | what |
|---|---|
| `src/mt_gearbox.*` | the shift state machine (pure, no SDK calls) |
| `src/mt_tuning.hpp` | every tunable, read through `SettingsSource`; binding texts |
| `src/mt_gauges.*` | HUD geometry from `gauges/gauges.js`, sheared vector digits, draw lists (pure) |
| `src/mt_settings_g6.hpp` | `SettingsSource` over `g6::Settings` |
| `src/manual_transmission.cpp` | the plugin: SDK glue only |
| `tests/` | `mt_unit_test` (state machine, tuning, gauges), `mt_mock_test` (the plugin on the mock car and mock settings) |
| `package/` | `mod.json`, `settings.json` (owned by the integration branch) |

## Controls and modes

| action | settings key | default (key / Xbox button) |
|---|---|---|
| `mt.shift_up` | `shift_up` | E / B |
| `mt.shift_down` | `shift_down` | Q / X |
| `mt.clutch` | `clutch` (shown in manual_clutch) | LSHIFT / LB (digital) |

- RB stays free, so the Mods menu chord RB + D-pad right never shifts.
- The settings own the bindings: the whole action is rebound at load and on every change event (an older ini line
  cannot shadow it). An **analog clutch** is an ini extra: add a trigger term, `mt.clutch = KEY_LSHIFT, PAD_LB, PAD_LT`
  in `gta6mod_input.ini`; the mod keeps trigger terms of `mt.clutch` when it rebinds.
- The three actions are claimed only while the mod is active (driver seat, in play, not an aircraft, no menu, a manual
  mode, drivetrain available). With LarpCity's input page the claim holds back the pad buttons and the bound keys
  (E, Q, LSHIFT). **Spec rule 4a:** a pad-button claim does not stop LarpCity's keyboard stand-in key for that button;
  the runtime does not read LarpCity's `controls.ini`, so the SDK cannot know those keys. Bind the same key in the
  setting to claim it.
- Modes (`mode`): **auto** (the mod holds nothing; the HUD still shows), **manual** (buttons, the clutch is automatic),
  **manual_clutch** (the player works the clutch). No stalling in any mode (`stall` is read and ignored: the game holds
  the engine at idle and no SDK target can stop it).
- **Menus:** while any menu has the input (the overlay menu, or a menu holding the input modal such as g6modmenu) the
  mod reads no input (the SDK reports every action released) and **holds nothing**: no gear pin, no open clutch, no
  throttle cut, no claims. The game drives the car as an automatic meanwhile; when the menu closes the mod takes the
  car's current gear. The gauges keep drawing.

## How a shift is built (all as drivetrain targets, refreshed every tick)

| phase | targets |
|---|---|
| hold | gear = held gear (blocks the automatic and instant upshifts); limiter bounce at `limiter_fraction` x rev limit with `limiter_band_rpm`; reverse clamp (brake never drives a forward gear forward). manual_clutch: clutch = pedal |
| engage | gear = new gear; clutch = **exactly 0**; shift time = `shift_time_ms` x `shift_open_share`; throttle absolute 0 (torque cut) up, `blip_throttle` down with rev_match; engine MATCH_GEAR(new gear) on every upshift and on downshifts with rev_match. Ends when the reading shows the new gear (`engage_timeout_ms`: missed, old gear back) |
| close | clutch ramps 0 -> 1 and the throttle is scaled by the same ramp over the rest of the shift time; one tick at clutch 1, then the clutch goes back to the game |

- **Downshift rev match:** predicted engine speed = engine x overall(new) / overall(old) (the ratio array times the
  final drive; the final drive cancels) while the clutch is locked; otherwise the learned wheel factor x vehicle speed.
  A downshift that would pass the rev limit by more than `overrev_margin_rpm` is refused: a missed shift (strong
  rumble), the gear stays.
- **Rev limiter:** at the limit in a held gear the bounce target cuts and restores power; no automatic upshift.
- **manual_clutch:** pedal fully in (`clutch_full`) = clutch exactly 0: a shift engages at once (a downshift gets an
  engine match for `clutch_match_ms` with rev_match), N on the HUD, free revving (neutral revving, launch). Pedal out:
  the clutch closes no faster than `clutch_release_ms` (a clutch kick dumps it that fast), then goes back to the game.
  A shift without the pedal uses the automatic sequence, `clutchless_shift_factor` times longer.
- **Reverse:** from 1st below `reverse_max_kmh`, a downshift engages R; from R an upshift engages 1st. Faster: missed.
- **Exclusions** (nothing held, nothing claimed): on foot, passenger, aircraft, paused, a menu, auto mode, drivetrain
  unavailable (reason logged once and shown on the HUD for 5 s), no reading, continuous ratio, fewer than 2 forward
  gears or no engine (the SDK has no electric flag: these are the proxies).
- **Feedback:** `SET_CONTROL_SHAKE` on each engage (`shift_rumble_*`) and a stronger one on a missed shift
  (`missed_rumble_*`).

## Settings

Package keys (`package/settings.json`): `mode`, `shift_time_ms` (50-600, default 180; presets: street 250, sport
180, race 100), `rev_match`, `stall` (unsupported), `shift_up`, `shift_down`, `clutch` (keybinds), `show_gauges`,
`gauge_scale` (scales both gauges), `needle_color`. Every change applies at the next tick (change events).

Optional keys the mod reads when `settings.json` declares them (otherwise the built-in value below, no warning). All
uncalibrated, tune live:

| key | default | range | meaning |
|---|---|---|---|
| `speed_unit` | kmh | kmh, mph | digital speed and speedometer scale |
| `rumble` | true | | shift / missed-shift rumble |
| `shift_open_share` | 0.40 | 0.1-0.9 | part of the shift time with the clutch open |
| `downshift_time_factor` | 1.2 | 0.5-3 | downshifts take this much longer |
| `clutchless_shift_factor` | 2.0 | 1-4 | manual_clutch, shifting without the pedal |
| `blip_throttle` | 0.70 | 0-1 | throttle while a downshift is open |
| `overrev_margin_rpm` | 300 | 0-2000 | refuse a downshift above rev limit + this |
| `limiter_fraction` | 0.97 | 0.85-1 | bounce limiter at this part of the rev limit |
| `limiter_band_rpm` | 300 | 50-1500 | the bounce falls this far before power returns |
| `shift_light_fraction` | 0.92 | 0.5-1 | shift light from this part of the rev limit |
| `reverse_max_kmh` | 5 | 1-20 | R <-> 1 only below this |
| `clutch_deadzone` | 0.05 | 0-0.3 | pedal travel ignored at the top |
| `clutch_full` | 0.90 | 0.5-1 | pedal at or past this = clutch fully open |
| `clutch_release_ms` | 60 | 0-500 | fastest pedal release |
| `clutch_match_ms` | 150 | 0-1000 | engine match after a pedal downshift |
| `engage_timeout_ms` | 600 | 200-3000 | a shift not engaged by then is missed |
| `shift_rumble_ms`, `shift_rumble_strength` | 60, 0.35 | | engage rumble |
| `missed_rumble_ms`, `missed_rumble_strength` | 220, 1.0 | | missed-shift rumble |

## HUD

`gauges/gauges.js` ported to the draw API (`TACH_GEOMETRY`, `DIAL_GEOMETRY`, `COLORS`, `SKEW_DEG`, `needlePolygon`,
`splitSpeed`): an open-arc tachometer without a face and a smaller round speedometer, lower right, scaled by the
resolution (1 at 1080p, a DPI floor) and `gauge_scale`; shown while driving and `show_gauges`, also while a menu is
open. Scales come from the reading (rev limit and redline; top speed from the rev limit, the top gear and the learned
wheel factor), defaults 9000 / 7500 rpm and 320 km/h (200 mph). Speed from `GET_ENTITY_SPEED`.

The big italic digits (gear, the 3-cell speed, the speedometer number) and the gear letters N / R are vector glyphs:
seven-segment polygons and strokes, sheared by -12 deg, on `convex_poly_filled`. The overlay font is a 13 px bitmap
font that cannot be sheared and goes soft when scaled; scale labels and unit labels use it upright.

**SDK gap:** the draw API has no italic/shear for text and no scalable font. For text in the reference's look the
draw API needs either a font-loading call (a TTF at a pixel size, glyph quads with a shear parameter on `text`) or a
vector digit/letter helper in the SDK so every mod does not carry its own.

## Verified only in the mock

Everything: the mock car (`sdk/docs/vehicle.md`, "Mock car") is not GTA VI's drivetrain. `mt_mock_test` shows: no
targets or claims on foot, as passenger, pilot, paused, with the drivetrain off or a menu open; 1st held under the
limiter (a saw-tooth just under 97 % of the rev limit, instant upshift blocked); upshift engaged after 80 ms and closed after 208 ms
(16 ms ticks); a rev-matched downshift; a missed over-rev downshift; reverse at a standstill and the reverse clamp;
controller presses B / X / LB; a settings change rebinding shift_up; the mode change to manual_clutch; release on exit
and at stop; the HUD transcript `sdk/tests/ui/manual_transmission_hud.ui.txt`.

## Live checks, in order

From `sdk/docs/vehicle.md` (the drivetrain's), then the mod's own:

1. The readers in play: seat / vehicle against `IS_PED_IN_ANY_VEHICLE` / `GET_VEHICLE_PED_IS_USING` (driver,
   passenger, pilot, paused, map, cutscene); does the ECS id at +0x9c change when a slot is reused.
2. `[drivetrain] enable=1` with a no-op target: `applied_throttle` rises, `owner_mismatch` 0, `read()` agrees with the
   RPM native, one automatic shift seen in gear / target gear.
3. Clutch modes and gear layouts of a sports car, a muscle car, a truck and a bike.
4. Gear pin, clutch (neutral revving at 0, slip at 0.5, mode restored), shift time, throttle (blip, limiter saw-tooth,
   reverse clamp), engine target, teardown restore, substeps per tick and the physics thread.
5. `SET_CONTROL_SHAKE`: the pad shakes; the scale of the third argument.
6. The mod: the HUD appears only while driving; B / X shift; LB clutch in manual_clutch; upshift time near
   `shift_time_ms` with no jolt; downshift revs meet the gearbox (no jolt in the car); the over-rev refusal at a
   plausible speed; the limiter bounce sounds like one; R only near a standstill and brake in 1st does not creep.
7. `GET_ENTITY_SPEED` units (m/s) against the game's own speed; the speedometer and the learned top-speed scale.
8. Open g6modmenu while driving at the limiter: no shift from menu navigation, claims released, the car keeps
   driving (automatic), the mod takes the gear back on close.
9. With LarpCity's page (`LARP_TRAINER=1`): B / X / LB and E / Q / LSHIFT held back from the game while driving, given
   back on foot; which stand-in keys LarpCity maps to B / X / LB (rule 4a).
10. Tune every value marked uncalibrated.
