# Race building blocks (route, race progress, AI driving, blips, status opt-in)

Groundwork for the "Pink Slips" street-race mod: script-layer helpers over natives, no host ABI change. Build
1.0.2.1. **Nothing here has run in game** (gap G-132): the slot layouts are read from the handlers (static RE), the
defaults are values read at the game's own script call sites, and every behaviour shown offline is the mock's.
Sources: `findings/races/00_race_scripting_re_report.md` §3-6, 8, 9, `01_race_natives.md`, `02_scripts_full_read.md`
§2, and the handler reads listed below (the decompiled image).

| Piece | Python | Luau | Game calls |
|---|---|---|---|
| route.recording | `gta6mod.game.route` (`Recording`) | `@gta6/route` (`route.recording`), also `game.route` | yes |
| race.progress | `gta6mod.race` (`Route`, `RaceProgress`, `closest_index`, `distance_along`) | `@gta6/race` | **none** (pure) |
| ai.drive | `gta6mod.game.ai` | `@gta6/ai`, also `game.ai` | yes |
| ui.blip | `gta6mod.game.blip` (`Blip`) | `@gta6/blip`, also `game.blip` | yes |
| ui.objective | `gta6mod.ui.objective` (unchanged, G-087 / G-120) | `@gta6/ui` `ui.objective` | yes |
| status opt-in | `Mod.allow_observed(...)` | `m.allowObserved(...)` | no (host policy) |

C and C++: the generated `natives.h` / `natives.hpp` already expose every native below; the SDK has no hand-written
C++ script layer (entities, players, ...) to extend, so no C++ helpers were added. The C++ direct invoker has no
status gate of its own.

## Route: waypoint recordings

| Native | Hash | Handler | Signature | Read in the handler |
|---|---|---|---|---|
| REQUEST_WAYPOINT_RECORDING | `9EEFB62EB27B5792` | `0x144a8d750` | `u>n` | slot 0 = 32-bit key (findings 01) |
| GET_IS_WAYPOINT_RECORDING_LOADED | `CB4E8BE8A0063C5D` | `0x144a83bf0` | `u>b` | as above |
| REMOVE_WAYPOINT_RECORDING | `FF1B8B4AA1C25DC8` | `0x144a8d380` | `u>n` | as above |
| WAYPOINT_RECORDING_GET_NUM_POINTS | `5343532C01A07234` | `0x144a979d0` -> `0x144a98160` | `uI>b` | writes 0, then the u16 count when loaded (`FUN_141ca4790(hash, 0)`); false when not loaded |
| WAYPOINT_RECORDING_GET_COORD | `2FB897405C90B361` | `0x144a97970` -> `0x144a981a0` | `uiV>b` | index compared **unsigned** with the count (a negative index is out of range); 16-byte copy of point `index` (stride 0x50) |
| WAYPOINT_RECORDING_GET_CLOSEST_WAYPOINT | `B629A298081F876F` | `0x144a978f0` -> `0x144a98200` -> `0x1453532e0` | `uwIqq>b` | hash, packed coord (slots 1-2), int* (3), **start (4) and end (5) index, both 32-bit** (nativedb has neither); see below |
| GET_WAYPOINT_DISTANCE_ALONG_ROUTE | `A5B769058763E497` | `0x144a87a10` -> `0x144aa9dc0` -> `0x1455b0d40` | `ui>f` | see below |

**Closest point search** (`0x1453532e0`, ported as `race.closest_index` / `race.closestIndex`): `span = end == -1 ? -1
: max(1, end - start)` is taken from the **unclamped** start, then the start is clamped to 0; the search covers
`[start, start + span)` capped at the count (`-1`: to the last point); squared 3D distance (`w` lane zeroed); the first
minimum wins (strict `<`); -1 when the range is empty. The handler returns true when the index is >= 0, and writes the
out-int only when the recording is loaded. Scripts pass `0, -1`.

**Distance along** (`0x1455b0d40`, ported as `race.distance_along`): the summed 3D segment length from point 0 to point
`min(index, count - 1)` (rsqrt plus one Newton step in the game; exact `sqrt` in the port); 0 for a negative index, no
points, or a recording that is not loaded.

Wrapper rules: `load(timeout)` requests and waits, and removes the request on timeout; `point_count()` is None when not
loaded and refuses a count above 0xFFFF; `points()` refuses a hole inside the count. A negative index in a raw 64-bit
(`q`) slot travels as its 64-bit two's complement in both twins (-1 is `0xFFFFFFFFFFFFFFFF`); the handlers read these
slots 32 bits wide.

## Race progress (pure)

`Route(points, closed)` is the polyline (a closed route adds a segment from the last point back to the first; a last
point within 1 cm of the first is dropped, so a recording that returns to its start works). `RaceProgress(route,
racers, laps, checkpoints | checkpoint_every_m, off_route_m=25, back_m=30, ahead_m=120)` tracks the racers:

- **Progress** is the projection of a racer's position on the route, searched only in the window `[progress - back_m,
  progress + ahead_m]` (around the loop on a closed route), so a route that passes near itself cannot make a racer jump
  ahead. Farther than `off_route_m` from the route in that window: `off_route` (once), no progress; back within it:
  `on_route`. A racer who rejoins more than `ahead_m` further on stays off route until it comes back: shortcuts do not
  count.
- **Start**: a racer first seen in the second half of a loop is on the grid behind the line (negative progress), so
  the lap line is crossed at `length`, not at once.
- **Checkpoints**: point indices (the game scripts use recording indices) or one every N metres; the lap line (route
  end = start of a loop) is always the last one. A checkpoint fires when the racer's high-water progress first passes
  it, so driving back and forth never repeats an event. Several can fire in one update.
- **Times** of crossings are interpolated between the two updates around them, so racers who cross in the same update
  are ordered by when they crossed; exactly equal times keep the racer list order. Lap times use the same times.
- **Laps and finish**: a lap ends at the lap line; the race ends after `laps` laps (more than one lap needs a closed
  route). `dnf(racer)` takes a racer out. `standings()`: finished racers by time, then running racers by progress, then
  DNFs; ties keep the list order.
- Python events are `RaceEvent` (`kind`, `racer`, `time_ms`, `lap`, `checkpoint` 0-based, `place`, `lap_ms`,
  `offset`); Luau events are tables with `timeMs`, `lapMs` and a **1-based** `checkpoint`. The Luau module performs
  the same floating-point operations in the same order, so the two produce the same events (checked by the example's
  golden log in both languages).

## AI driving

| Helper | Native, handler | Slots read; defaults (source) |
|---|---|---|
| `drive_to_coord` / `driveToCoord` | TASK_VEHICLE_DRIVE_TO_COORD `E2A2AA2F659D77A7`, `0x1444c9120` -> `0x1444da7d0` -> `0x1444da850` | ped 0-1, vehicle 2-3, packed coord 4-5, speed 6 (float, in a register), `p7` slot 7 (value 2 ORs 0x400 into the planner flags), slot 8 **never read**, `driving_flags` slot 9 (passed to the route planner `0x141945420` with the coord), `stop_range` slot 10 (float), `straight_line_dist` slot 11 (negative -> 20.0). z <= -200 -> ground z. Defaults (9edaab12 `func_11446c`): `0, 0, 0, 1.0, -1.0` |
| `follow_recording` / `followRecording` | TASK_VEHICLE_FOLLOW_WAYPOINT_RECORDING `3123FAA6DB1CF7ED`, `0x144a95de0` -> `0x144a99f10` | 24 slots: ped, vehicle, recording 4, style 5, start 6, flags 7, `p8` 8, `p9` 9, `p10` 10 (bool), stopping distance 11, 12 (bool), 13-15, a 24-byte block 16-18, 19, 20, 21 (bool), 22, 23. Defaults (9edaab12 `func_d7763`): style `0x2204`, flags `|2` when start is -1, `p8` -1, stopping 2.0, slots 12-14 0, slot 15 -1, 16-18 0, `p19` 30, 20-22 0, `p23` -1.0. **`p9` and `p10` are caller values at that site: -1.0 / false are assumptions** |
| `wander` | TASK_VEHICLE_DRIVE_WANDER `480142959D337D00`, `0x1444c9430` | speed 4 (float), style 5, slot 6 bool. `freewaychallenge`: `50.0, 0x00100017, 0` |
| `set_cruise_speed` | SET_DRIVE_TASK_CRUISE_SPEED `5C9B84BD7D31D908`, `0x1444c2d50` -> `0x1444eef40` | applies only when the ped is the driver of a vehicle with a drive task |
| `set_driving_style` | SET_DRIVE_TASK_DRIVING_STYLE `DACE1BE37D88AF67`, `0x1444c2db0` -> `0x1420f4370` | ped, raw style int |
| `override_playback_speed` / `use_default_playback_speed` / `pause_playback` / `resume_playback` | VEHICLE_WAYPOINT_PLAYBACK_* `121F0593E0A431D7` (`0x144a96f40`, vehicle + float slot 2), `5CEB25A7D2848963`, `8A4E6AC373666BC5`, `DC04FCAA7839D492` | vehicle |
| `playback_progress` | GET_VEHICLE_WAYPOINT_PROGRESS `9824CFF8FC66E159` | int; "point reached" is the GTA V reading, not confirmed |
| `clear_vehicle_tasks` | `_CLEAR_VEHICLE_TASKS` `141BC64C8D7C5529`, `0x1444bd7d0` -> `0x145e538a0` | the 16-byte vehicle handle |
| `racer_setup` | SET_DRIVER_RACING_MODIFIER / ABILITY / AGGRESSIVENESS (float slot 2 each) + DRIVING_STYLE | 9edaab12 `func_44dcd` with its flag on: 1.0, 1.0, 1.0, style `0xAB00`; its 18 ped config flags are not applied |

**Driving styles and flags are raw ints.** No bit is confirmed, so there are no named flag constants; `STYLE_ACTIVITY_RACER
= 0xAB00`, `STYLE_ACTIVITY_FOLLOW = 0x2204`, `STYLE_FREEWAY_WANDER = 0x00100017` are values read at script sites, named
after where they were read.

Avoided on purpose (findings 00 §9 and handler reads):

- SET_DRIVE_TASK_MAX_CRUISE_SPEED: the hash-named handler `0x1444c2e30` resolves the ped and **does nothing else** in
  1.0.2.1; the three same-named handlers (PED `3A1A81F19DEF4515`, PED `AC30BA7E929874F3`, UNKNOWN `F65882008D1FD59B`) are
  aliases by body similarity only. Not wrapped.
- TASK_VEHICLE_DRIVE_TO_DESTINATION, TASK_VEHICLE_MISSION*, `_TASK_VEHICLE_FOLLOW_WAYPOINT_RECORDING_2`: layouts not
  read. CLEAR_PED_TASKS: its handler reads a bool in slot 2 of unknown meaning. IS_WAYPOINT_PLAYBACK_GOING_ON_FOR_VEHICLE:
  the binding (`iiq>b`) does not look like a vehicle handle; the ped twin takes a recording hash in slot 2. Not wrapped.
- `cluster:3nn_unanimous` names and `E5EC700566989DBA` (meaning unknown).

## Blips

A blip is a 32-bit id. BLIP_ADD_FOR_COORDS `554D9D53F696D002` (style hash, packed coord) -> id; SET_BLIP_SPRITE
`74F74D3207ED525C` (id, hash, bool slot 2 of unknown meaning); BLIP_ADD_MODIFIER `662D364ABF16DE2F` (id, hash) -> bool;
DOES_BLIP_EXIST `CD82FA174080B3B1`; GET_BLIP_COORDS `201C319797BDA603`; SET_BLIP_COORDS `4FF674F5E23D49CE`.

**Removing a blip.** REMOVE_BLIP (`F2C3C9DA47AAA54A`, handler `0x1444c2080` -> `0x145e53300`) reads the id **through a
pointer** (`mov r8d, dword [rsi]` at `0x145e53335`) and writes 0 back (`0x145e53355`) once its remove call succeeds:
an in/out `Blip*`, signature `J>n` (the in/out int code, `sdk/docs/native-signatures.md`). `Blip.remove()` /
`b:remove()` pass the id and keep the value read back (0 when removed). `_CLEAR_BLIP` (`01B928CA2E198B01`, by value)
reaches a different function (`0x142a57b80`); that it removes is not shown, and it is not used.

**Missing:**

- Style, sprite and modifier hashes: the race scripts' values were not read, so none are named.
- BLIP_ADD_FOR_ENTITY (`23F74C2FDA6E7C61`, handler `0x1444bc040`): slots 3-7 (two 32-bit values, a 16-byte block, a bool)
  are not known. Not wrapped.

The objective line is the existing `ui.objective` (G-087, G-120).

## Status opt-in (G-085)

Real backends refuse every native whose re-db status is not `verified` unless the runtime runs with
`allow_unverified`; nearly everything, including all natives here, is `observed`. The global policy is unchanged. A mod
can instead opt in to **exactly the natives it calls**:

```python
m = Mod("street_race")
m.allow_observed(route.NATIVES, ai.NATIVES, blip.NATIVES, "ENTITY.FREEZE_ENTITY_POSITION", ...)
```
```lua
local m = game.mod("street_race")
m.allowObserved(game.route.NATIVES, game.ai.NATIVES, game.blip.NATIVES, { ["ENTITY.FREEZE_ENTITY_POSITION"] = "7D9EFB7AD6B19754" })
```

Rules (the same in both hosts):

- Only natives whose resolved status is **`observed`** are admitted. An `unverified` GTA V seed guess never is.
  Python refuses an unknown name or hash and a non-`observed` native when the grant is made (`ValueError`, nothing
  granted); Luau takes hashes (Luau has no name table: the helper modules' `NATIVES` tables map names to hashes, and a
  Python test checks them against the generated table) and the host checks the status at each call.
- The grant belongs to the mod and ends when the mod stops, **after** its `on_stop` / `onStop` cleanup (which may still
  need the natives). Granting logs `observed natives allowed for this mod: N` once per change.
- **Limit:** the hosts do not track which mod makes a call, so while a grant is active any script in the same host
  reaches those natives. The opt-in is an explicit per-mod decision, not isolation between mods.
- It is not a safety check: an `observed` native's argument types are static evidence only.

Offline, `g6_luau_runner --strict-status` runs a Luau mod as in game (no `allow_unverified`); in Python, use a backend
with `accepts_unverified = False` (`tests/python/test_race.py`). The street_race example passes both on its opt-in alone.

## Mock world

The Python mock (`runtime/mock_race.py`) and the C mock (`runtime/src/mock_world.cpp`) share these rules:

- **Recordings**: `g6_mock_race_loop` (joaat `0x6967e5ec`): a 100 x 50 m rectangle at z 15 from (-1000, -1990), points
  every 10 m, the last equal to the first (31 points, 300 m); `g6_mock_race_sprint`: 30 points every 10 m from (-1000,
  -1990) towards +y. 20 m/s at every point. REQUEST loads one 100 ms later; unknown hashes never load; REMOVE unloads. The
  readers follow the handler rules above.
- **Drive tasks**, one per vehicle (a new one replaces the old): follow-recording needs the ped in that vehicle and a
  loaded recording (else `drive task refused 0xVEH: follow 0xREC`); it starts at the start index (-1: the nearest point),
  moves at the vehicle's playback override speed if set, else its cruise speed, else 20 m/s, and ends at the last point
  (`drive task done 0xVEH`). Drive-to-coord moves straight at its speed and ends within its stop range. Wander only
  records the task. A frozen or paused vehicle does not move. Each tick: velocity = direction x speed, heading along it,
  peds in the car move with it; task positions are doubles, entity positions their float32. A car moved by
  SET_ENTITY_COORDS continues from there. Logs: `drive task follow|goto|wander ...`, `drive tasks cleared 0xVEH`.
- GET_VEHICLE_WAYPOINT_PROGRESS: the last point a follow task reached, -1 without one. Cruise speed reaches only a
  vehicle that has a task and the ped in it. Driver values and driving styles are stored per ped.
- **Blips**: ids from 1, `blip N added: style 0xS at X Y Z`; exist, coords, set coords, sprite, modifier (true for an
  existing blip); REMOVE_BLIP removes an existing blip (`blip N removed`) and writes 0 back, any other id is left as
  it was.
- **Racer registry ids** (added to the script entity registry): peds `0xA101..0xA103` (`0x2101..0x2103`), vehicles
  `0xA111..0xA113` (`0x2111..0x2113`).

## Example: street_race

`examples/python/street_race.py` and `luau/examples/street_race`: E starts a two-lap race on `g6_mock_race_loop`
(checkpoints every 100 m) against three AI drivers (registry ids above, 20 / 22 / 25 m/s by playback override):
grid behind the line, racer setup, one checkpoint blip (removed when the race ends or the mod stops), countdown on the objective line, follow-recording tasks
re-issued at each lap line, results, DNF for racers still running 3 s after the last AI driver finishes.

```
python -m gta6mod run sdk/examples/python/street_race.py --ms 40000 --press INPUT_CONTEXT@496
g6_luau_runner sdk\luau\lib sdk\luau\examples\street_race\init.luau 40000 --press INPUT_CONTEXT@496 [--strict-status]
```

Both log the 35 lines of `tests/race/street_race.log.txt` (ending `standings: ai3, ai2, ai1, you`). **The recording,
the registry ids and the blip style are mock-only**: in game a mod has no ped-spawn path (findings 00 §8 item 5), no
known race-loop recording and no known blip style.

## Live checks (G-132)

1. Recording natives: REQUEST + LOADED on a recording `vehicleracing` streams (`0x298bc818`, `0x88721f55`,
   `0xec882b3d`, `0xc5648b69`), then NUM_POINTS, GET_COORD for every point, CLOSEST with `0, -1` and with a window,
   DISTANCE_ALONG; compare CLOSEST/DISTANCE with `race.closest_index` / `distance_along` on the read points.
2. Follow-recording on a driver in a car with the defaults above; read GET_VEHICLE_WAYPOINT_PROGRESS while it drives;
   override speed, pause/resume, `_CLEAR_VEHICLE_TASKS`. Note what `p9` and `p10` do.
3. Drive-to-coord with `p7` 0 and 2 and two `driving_flags` values; `racer_setup` (does style 0xAB00 change behaviour).
4. Cruise speed on a driver with and without a drive task.
5. BLIP_ADD_FOR_COORDS: which style hashes make a visible blip; SET_BLIP_COORDS moves it.
6. Every helper on a runtime without `allow_unverified`, opted in through `allow_observed`.
