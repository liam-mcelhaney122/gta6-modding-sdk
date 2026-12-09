# Vehicle state and drivetrain (API 0.6)

API 0.6 adds two tables to the host API: `g6_host_api.vehicle_state` (is the player driving, which vehicle, in play)
and `g6_host_api.drivetrain` (reads of the transmission and engine, and **targets** the runtime's physics hooks
apply). A manual-transmission mod is written on these alone: it holds no offsets and no hooks of its own
(`docs/sdk_needs_manual_transmission.md` in the repository root).

**Status: verified offline only.** Every rule below is tested against the mocks (the C mock DLL, the pure-Python
mock, the Luau runner, the in-game Python host test on the C mock) and the runtime's offline self-test, which also
runs the runtime's own wiring over the 1.0.2.1 file image. **Nothing here has run in the game.** The drivetrain ships
**disabled** (`[drivetrain] enable=0`) until its first live check. The live checks are listed at the end.

Background: the readers and their offsets are in `findings/vehicle/05_player_vehicle_state.md` and
`sdk/docs/vehicle_state_abi.md`; the drivetrain module, its hook sites and the target rules in
`sdk/docs/drivetrain_abi.md` and `findings/vehicle/02`, `04`.

## What a mod gets

| Piece | C (`gta6mod.h`) | Python | Luau |
|---|---|---|---|
| get the tables | `g6_vehicle_state_get(api)`, `g6_drivetrain_get(api)` (NULL on a 0.5 runtime) | `gta6mod.vehicle.available()`, `vehicle.drivetrain.available()` | `vehicle.available()`, `drivetrain.available()` |
| seat, vehicle, in play | `read(&state)`, `seat()`, `player_vehicle()`, `in_play()`, `vehicle_is_aircraft(id)`, `cinematic_camera_active()` | `vehicle.state()`, `player.vehicle_state()`, `vehicle.seat()`, `vehicle.player_vehicle_id()`, `vehicle.in_play()`, `vehicle.is_aircraft(id)`, `vehicle.cinematic_camera_active()` | `game.player.vehicleState()`, `vehicle.read()`, `vehicle.seat()`, `vehicle.playerVehicleId()`, `vehicle.inPlay()`, `vehicle.isAircraft(id)`, `vehicle.cinematicCameraActive()` |
| drivetrain reading | `read(0, &reading)` | `vehicle.drivetrain.read()` / `hold.read()` → `Reading` or None | `drivetrain.read()` / `h:read()` → table or nil |
| one-shot targets | `set_targets(0, &targets)` | `vehicle.drivetrain.set_gear(2)`, `set_clutch`, `set_throttle`, `scale_throttle`, `set_limiter[_rpm]`, `clamp_reverse`, `set_engine[_rpm]`, `match_gear`, `set_shift_time`, `targets(...)`, `release(...)`, `clear()` | `drivetrain.setGear(2)`, `setClutch`, `setThrottle`, `scaleThrottle`, `setLimiter[Rpm]`, `clampReverse`, `setEngine[Rpm]`, `matchGear`, `setShiftTime`, `send(spec)`, `release(kinds)`, `clear()` |
| held targets | (refresh yourself) | `m.drivetrain()`, `player.drivetrain()`, `Vehicle.drivetrain`: `Hold` with the same setters, `release(*kinds)`, `held`, `active`, `lost`, `last_status` | `m.drivetrain()`, `game.player.drivetrain()`, `veh:drivetrain()`: `h:setGear(2)` ..., `h:release(...)`, `h:held()`, `h:active()`, `h.lost`, `h.lastStatus` |
| status | `status(&st)` | `vehicle.drivetrain.status()` → `Status` | `drivetrain.status()` |
| rumble | (natives) | `game.vibrate(ms, strength=1.0, pad=0)` | `game.vibrate(ms, strength?, pad?)` |
| constants | `G6_SEAT_*`, `G6_VWHY_*`, `G6_DT_*` | `Seat`, `Why`, `HookState`, `GEAR` ... `SHIFT_TIME`, `REVERSE`, `RAD_TO_RPM` | `game.Seat`, seat / why / hooks as strings, `drivetrain.bit(name)`, `drivetrain.REVERSE`, `drivetrain.RAD_TO_RPM` |

Python names are snake_case and Luau names camelCase; the meanings are the same (`sdk/docs/drivetrain_abi.md`
section 7 proposed the snake_case set). Seats in Luau are `"none"`, `"driver"`, `"aircraft_pilot"`, `"passenger"`;
reasons are the `G6_VWHY_*` names in lower case (`"on_foot"`, `"game_paused"`, ...).

## Vehicle state

- Every call is a memory read in the runtime: any thread, no natives, no locks, no allocation, SEH-guarded. Also
  usable from a UI frame callback.
- `seat` is `DRIVER` only in play, in the driver seat, of a vehicle that is not a plane or helicopter
  (`AIRCRAFT_PILOT` then). `PASSENGER` means another ped (or nobody readable) drives.
- `vehicle_id` / `playerVehicleId` is an **opaque id** (the entity address in the game): compare it from tick to tick;
  never treat it as an address or an entity handle. It is reported in any seat and while paused; 0 on foot.
- One `read` is one pass, not a snapshot of one game frame: expect a frame or two of `PASSENGER` / on foot while
  getting in or out.
- On a build the runtime does not support, or before identity accepted the build, every answer is none / 0 / false and
  `why = UNBOUND`.

| `why` | meaning |
|---:|---|
| 0 ok | |
| 1 unbound | readers not bound (unsupported build, refused image, runtime not initialised) |
| 2 frontend | front-end flag (its gate is off on 1.0.2.1) |
| 3 game_paused, 4 second_pause, 5 pause_tokens | paused |
| 6 map_open | nothing reports the map yet |
| 7 no_player, 8 bad_player | no local player (front end, loading), or unreadable |
| 9 on_foot | |
| 10 bad_ecs, 11 bad_vehicle | a table or the vehicle failed a plausibility check |
| 12 driver_unknown | in a vehicle, but the seat could not be read: `seat` answers none |

## Drivetrain

### Model

- A mod never runs on the physics thread. It **reads** the drivetrain and sets **targets** from its script tick; the
  runtime's hooks apply them on every physics substep.
- **Each target lapses on its own** `lapse_ms` after its last refresh (default 250 ms, per call 50..2000). When it
  lapses, the next physics substep puts back what the runtime changed (the clutch mode, the gear limits). A mod that
  stops refreshing hands the car back within a quarter of a second. The lapse clock is wall time in the game (it runs
  on during a pause) and the mock game clock in the mocks.
- **Holds** (script layer) refresh targets for you: a setter takes effect now and is re-sent every tick (Python
  scheduler script `gta6mod.drivetrain`, Luau script `gta6.drivetrain`) until `release()`. A hold follows the vehicle
  the player drove when its first target was accepted: in another vehicle or on foot every held target is dropped
  (`lost` says why) instead of moving to the next car. Paused or briefly a passenger of the same car, the targets stay
  held, the refresh is refused and the runtime lets them lapse; they apply again when the player drives again.
  `m.drivetrain()` holds are released by `m.stop()`; every hold is released by the host's stop event.
- `Vehicle.drivetrain` (Python) / `veh:drivetrain()` (Luau) is the same hold object on every access; it reads and
  applies only while the player drives that vehicle (checked with GET_VEHICLE_PED_IS_USING on each refresh).

### Rules (the runtime's, and the mocks')

- **Which vehicle.** `vehicle` 0 is the vehicle the player **drives**: driver seat, in play, not an aircraft. On foot,
  as a passenger, as a pilot or while paused, reads and targets return `G6_E_INVALID_ARG`. Other values are script
  handles: the runtime has no handle → entity resolver yet and refuses them.
- **Gear numbers.** -1 reverse, 1..N forward. 0 is never a target: there is no neutral gear; neutral is a clutch target
  of 0 with the gear left in place. A gear that does not exist on the vehicle is refused.
- **A pinned new gear engages only while the clutch engagement is exactly 0** in friction-clutch modes (the game
  compares with 0.0). Open the clutch target fully for the shift, or drop the clutch target and let the game's auto
  clutch do it. A clutch target forces the vehicle's clutch mode to 1 until it lapses.
- **A gear target blocks the game's instant upshift** (`upshift_blocked` counts the gated calls).
- **The engine target applies only while the clutch is open** (mode 3, or engagement ≤ 0.02), clamped to
  [idle, rev limit]. `MATCH_GEAR` aims at the gearbox speed of the named gear (+ offset).
- **The engine uses |throttle|.** The game's drive task turns the brake into a negative throttle near a standstill, so
  a pinned forward gear creeps forward; the reverse clamp target (`"forward"`) turns negative throttle into 0
  outside reverse.
- **Throttle**: absolute (replaces the game's shaped throttle, shift cuts included: a blip) or scale + [min, max] (a
  cut). **Limiter**: cut at the limit, release below limit − band, per substep. **Shift time**: the shift timer is held
  at 0 until the mod's time has passed, then the gearbox engages.
- Refusals (`G6_E_INVALID_ARG`): unknown bits, a size too small, gear 0 or out of range, non-finite values, an unknown
  mode, a limiter ≤ 0 or a negative band, an engine speed ≤ 0, a shift time outside (0, 10]. A clear-only request on a
  vehicle that cannot be resolved does nothing and succeeds. `G6_E_INTERNAL`: every target slot (8) is live.

### Units

Engine speed in rad/s everywhere (RPM = rad/s × 9.549296; `*_rpm` helpers convert). Clutch engagement 0 open .. 1
closed. Throttle -1..1. Seconds for the shift time and the shift timer. The reading's `uncertain` bits name the
fields whose meaning is static inference only (redline, idle, final drive, clutch mode names, clutch position,
gear map, engine throttle); the runtime reports all seven today.

### Unavailable

`status().available` is 0 and `reason` says why, and `read` / `set_targets` / `clear` return
`G6_E_NOT_IMPLEMENTED`:

| reason (runtime) | when |
|---|---|
| `runtime not initialised: ...` | the build was not accepted, or init has not finished |
| `hook sites not verified on this image: ...` | a signature, prologue, pin or component global did not check out |
| `[runtime] mode=readonly` / `observe`: `the drivetrain needs mode=full` | plugins do not load in those modes |
| `disabled: [drivetrain] enable=0 in gta6mod_runtime.ini ...` | the default until live check 1 |
| `start refused: ...` | e.g. `hook_prestep=1` with `hook_upshift=0` |
| `stopped (teardown)` | after the runtime stopped |

With the module running, a target that needs a hook that is turned off (`hook_*=0`) or that failed to install is
refused with `G6_E_NOT_IMPLEMENTED`; `status().hooks` is `failed` and `reason` holds the hook error.

### The runtime ([drivetrain] in gta6mod_runtime.ini)

| key | default | meaning |
|---|---|---|
| `enable` | `0` | `1` starts the module in `mode=full` (before the plugins load). Nothing is patched until a target is accepted. |
| `hook_prestep`, `hook_throttle`, `hook_clutch`, `hook_upshift` | `1` | each hook; `hook_upshift` is required with `hook_prestep` |
| `player_only` | `1` | targets only on the vehicle the player drives (with no handle resolver, `0` changes nothing) |
| `lapse_ms` | `250` | the lapse when a mod passes 0 (50..2000) |

Wiring (runtime.cpp): after identity accepts the build the readers are bound and the drivetrain sites verified (reads
only). The vehicle source is the vehicle the player drives (`vehicle_state`), with its ECS id (+0x9c) as the
generation. The first accepted target installs the four hooks on a worker thread. `drivetrain::tick()` runs after the
plugin scripts each tick. Teardown, the one cleanup path of a failed init and of an unload, stops the module after the
plugins' stop event and before they unload (targets dropped, originals restored by the physics side or from the
stopping thread, patches removed; trampolines stay allocated, the DLL is pinned), then unbinds the readers.

## Rumble: game.vibrate

`vibrate(duration_ms, strength=1.0, pad=0)` calls `SET_CONTROL_SHAKE(pad, duration_ms, round(strength × 255))`. The
native is present in the 1.0.2.1 manifest by hash (`48B3886C1358D0D5`, handler RVA `0x4bdbe10`, signature `iii>n`,
status *observed*); its name and argument meanings come from the GTA V NativeDB (`control, duration, frequency`). **Not
verified live**: whether the pad shakes, and the scale of the third argument. The mocks log
`control shake <pad> <ms> ms frequency <n>`.

## Offline: the mock car

`gta6mod_mock.dll` (C, `runtime/src/g6_vehicle_sim.h`) and the pure-Python mock (`python/gta6mod/vehicle_sim.py`, its
line-for-line twin) simulate the player's vehicle. `tests/python/test_vehicle.py` runs one scenario through both and
requires the same readings and counters every tick; `loader_selftest` checks that the mock's target rules equal the
runtime's `drivetrain_logic.hpp` on grids of inputs.

**This is not GTA VI's drivetrain.** It is a small model with the same interface rules, so a mod written against it
meets the same contract in the game. Every number is a property of the mock car, not a game value:

| part | the mock |
|---|---|
| gears | 7 slots: reverse −3.40 at index 0, forward 3.20, 2.10, 1.55, 1.20, 0.97, 0.80; final drive 3.70; wheel radius 0.34 m |
| engine | idle 84 rad/s (802 rpm), redline = rev limit 680 rad/s (6494 rpm), flat 420 N·m, drag 0.30 N·m per rad/s, inertia 0.25 kg·m², throttle cut from 98 % of the limit, speed clamped to [idle, limit] (no stall) |
| clutch | mode 1 (friction) by default; auto clutch opens at 10/s for a shift (and in 1st or reverse below 1 m/s without throttle), closes at 5/s; the engine follows the gearbox speed fully at engagement 1, not at all at 0 or in mode 3, by a blend in between |
| gearbox | automatic up at 90 % / down at 30 % of the limit, only while no shift is in progress, clamped to [min, max]; a shift waits for engagement exactly 0 (modes 1, 3, 4) and then a 0.25 s shift timer; instant upshift at 98 % unless a gear target lives; post-shift throttle cap max(0.2, engagement) for 0.2 s |
| car | 1500 kg, rolling 12 N per m/s, air 0.40 N per (m/s)²; a negative drive input brakes (9000 N) above 1 m/s forward and is a negative drive input below |
| physics | in `g6_mock_step` after the tick's scripts, substeps of at most 4 ms; stopped while paused |
| ids | `0x7FF600000000 + number × 0x1000` (the mock worlds use the entity handle as the number); vehicle type 0 for the car, 5 for an aircraft |

Limits of the mock: one simulated car (the last car the player sat in; it keeps being simulated after the player
leaves), so the 8-slot limit, `unmatched`, `owner_mismatch` and `faults` never move; hooks are "live" at once; no
traction, steering, wheels in the air, speed caps or gear snap; the real clutch stick/slip solver, launch logic and the
per-car shift delays are not modelled; the default clutch mode of real cars is unknown (live check 2) — try mode 0 with
`g6_mock_vehicle_clutch_mode(0)`.

| scenario flag (`g6_luau_runner`, `python -m gta6mod run`) | effect |
|---|---|
| `--vehicle driver@MS`, `passenger`, `pilot`, `exit` | the player takes that seat in the scenario's car (made at the player the first time), or flies a helicopter, or gets out |
| `--pause 0\|1@MS` | the game's pause: out of play, physics stopped, lapses go on |
| `--pedal V@MS` | the player's drive input −1..1 from MS on |

The player's `SET_PED_INTO_VEHICLE` (seat −1 driver, other seats passenger) also sets the vehicle state, and deleting
the player's vehicle puts the player on foot. C exports: `g6_mock_vehicle_seat`, `_pause`, `_pedal`,
`g6_mock_drivetrain_enable` (0 = unavailable, as `enable=0`), `g6_mock_vehicle_clutch_mode`, `_speed`, `_reset`.

The example `examples/python/drivetrain_probe.py` and its Luau twin `luau/examples/drivetrain_probe` log the same lines:

```
python -m gta6mod run sdk/examples/python/drivetrain_probe.py --ms 7000 --vehicle passenger@496 --vehicle driver@1008 --pedal 0.5@1008 --vehicle exit@6496
```

## Compatibility

- A 0.5 plugin keeps working on a 0.6 runtime: the two tables are appended after `input`, so every earlier offset is
  unchanged (`tests/c/vehicle_check.c` reads the input table through the 0.5 layout).
- A 0.6 plugin on a 0.5 runtime gets NULL from `g6_vehicle_state_get` and `g6_drivetrain_get` (the size check), and
  Python / Luau report the layer unavailable (`vehicle.available()` false; Luau calls error with
  "runtime older than API 0.6").
- ABI majors: `G6_VEHICLE_ABI_MAJOR 1`, `G6_DRIVETRAIN_ABI_MAJOR 1` (the proposal's 0 became 1 at wiring).
  `g6_dt_status` gained `available`, the physics call counts and `reason` (the proposal's `hook_error`).

## Checks still open (live)

From `sdk/docs/drivetrain_abi.md`, in order; nothing above replaces them:

1. The readers in play: `seat` / `player_vehicle` against `IS_PED_IN_ANY_VEHICLE` / `GET_VEHICLE_PED_IS_USING`, as
   driver, passenger, pilot, paused, on the map, in a cutscene; whether the ECS id at +0x9c changes when a vehicle slot
   is reused (the drivetrain's generation).
2. `[drivetrain] enable=1` with a no-op target (throttle SCALE 1.0): `applied_throttle` rises, `owner_mismatch` stays 0,
   `read()` agrees with the RPM native `D814232339602F53`, gear and target gear step through one automatic shift.
3. Clutch modes and gear layouts of a sports car, a muscle car, a truck and a bike.
4. Gear pin (no automatic shift, `upshift_blocked` rises, limits restored on lapse), clutch (neutral revving at 0,
   slip at 0.5, mode restored), shift time, throttle (blip, limiter saw-tooth, reverse clamp), engine target, teardown
   restore, substeps per tick and the physics thread.
5. `game.vibrate`: the pad shakes, and the scale of the frequency argument.
