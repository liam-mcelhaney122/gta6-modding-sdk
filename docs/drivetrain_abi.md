# Drivetrain API (wired in API 0.6)

Status, 2026-12-08: **wired** (API 0.6, `feat/abi-0.6-vehicle`): `gta6mod.h`, the host API table, the runtime
(`[drivetrain] enable=0` by default until live check 1), the mocks, Python (`gta6mod.vehicle`) and Luau
(`@gta6/drivetrain`). The reference for mods is [vehicle.md](vehicle.md); this page keeps the design notes and the
live checks. Differences from the proposal below: `G6_DRIVETRAIN_ABI_MAJOR` is 1; `g6_dt_status` gained `available`,
the physics call counts and `reason` (in place of `hook_error`); the Luau names are camelCase. **Nothing has run in the
game.** Every hook site, prototype and field comes
from static analysis of build 1.0.2.1 (`findings/vehicle/02`, `04`, and the disassembly re-read for this module).

The rule this serves: a manual-transmission mod is built only on the SDK. It holds no offsets and no hooks. It reads the
drivetrain and sets **targets**; the runtime's hooks apply them on every physics substep.

## 1. Model

- **Reads** run on the script thread and copy the transmission and engine fields of one vehicle.
- **Targets** are set per vehicle from the script tick. The physics thread reads them through a seqlock, so a
  half-written target is never applied.
- **Each target lapses on its own** after `lapse_ms` without a refresh (default 250 ms). When a target lapses, the
  physics side puts back what it changed:
  - the clutch mode `tx+0x50`;
  - the gear limits `tx+0xd8/+0xdc`.

  Everything else (throttle, clutch trio, engine speed, shift timer) is recomputed by the game every substep anyway.
  A dead or stopped mod therefore hands the car back to the game within `lapse_ms` plus one substep.
- **Vehicles** are keyed by entity pointer plus a generation number from the vehicle source, so a reused vehicle slot is
  never confused with the old car. The physics side also checks that the transmission's owner (`tx+0x00`) is still that
  entity, with the same id at `+0x9c`, before it writes anything.
- **Table size:** 8 vehicles. No allocation happens on the physics thread.

### Why 250 ms

- Script ticks follow the game frame. On this machine that is 40 to 65 ms. The worst 1 % of frames are about 66 ms
  (15 fps).
- 250 ms covers about four slow frames. A target therefore survives normal hitches, and a mod that stops refreshing
  releases the car within a quarter of a second.
- The clock is wall time (`GetTickCount64`). During a pause or a loading stall longer than 250 ms, targets lapse. The game
  drives the car until the mod's next tick refreshes them. That is at most one frame of physics after a stall.
- A mod can choose its own lapse per call: 50 to 2000 ms.

## 2. C ABI

These are proposed declarations for `gta6mod.h`. The C++ module mirrors them field for field (`Reading`,
`TargetRequest`, `Stats` in `drivetrain.hpp`), so the glue is a copy.

```c
#define G6_DRIVETRAIN_ABI_MAJOR 0
#define G6_DRIVETRAIN_ABI_MINOR 1
#define G6_DT_PLAYER_VEHICLE 0          /* vehicle argument: the player's current vehicle */
#define G6_DT_MAX_RATIOS 16

/* target bits (g6_dt_targets.set / .clear, g6_dt_reading.live_targets) */
#define G6_DT_GEAR          0x01u  /* pin the gear (gear numbers below); blocks the instant upshift */
#define G6_DT_CLUTCH        0x02u  /* clutch engagement 0..1; the vehicle's clutch mode is forced to 1 */
#define G6_DT_THROTTLE      0x04u  /* absolute, or scale + min/max */
#define G6_DT_LIMITER       0x08u  /* rev-limiter bounce: cut at limit, release below limit - band */
#define G6_DT_REVERSE_CLAMP 0x10u  /* negative throttle -> 0 (forward gears, or all gears) */
#define G6_DT_ENGINE        0x20u  /* engine speed target, applied only while the clutch is open */
#define G6_DT_SHIFT_TIME    0x40u  /* shift duration in seconds */

enum { G6_DT_THROTTLE_ABSOLUTE = 0, G6_DT_THROTTLE_SCALE = 1 };
enum { G6_DT_REVCLAMP_OFF = 0, G6_DT_REVCLAMP_FORWARD_GEARS = 1, G6_DT_REVCLAMP_ALL_GEARS = 2 };
enum { G6_DT_ENGINE_ABSOLUTE = 0, G6_DT_ENGINE_MATCH_GEAR = 1 };

/* uncertain bits (fields whose meaning is static inference only) */
#define G6_DT_UNC_REDLINE     0x01u
#define G6_DT_UNC_IDLE        0x02u
#define G6_DT_UNC_FINAL_DRIVE 0x04u
#define G6_DT_UNC_CLUTCH_MODE 0x08u
#define G6_DT_UNC_CLUTCH_POS  0x10u
#define G6_DT_UNC_GEAR_MAP    0x20u
#define G6_DT_UNC_THROTTLE    0x40u

typedef struct g6_dt_reading {
    uint32_t size;                     /* caller sets sizeof(g6_dt_reading) */
    uint32_t valid;                    /* 1 if every field was read and plausible */
    uint32_t uncertain;                /* G6_DT_UNC_* */
    int32_t  gear, target_gear;        /* -1 reverse, 1..N forward, 0 = not a numbered gear */
    int32_t  gear_index, target_gear_index, gear_count;
    int32_t  reverse_index, first_forward_index, min_gear_index, max_gear_index, forward_gears;
    uint32_t ratio_count;
    float    ratios[G6_DT_MAX_RATIOS]; /* signed; negative = reverse */
    float    final_drive, overall_ratio;
    float    engine_rad_s, engine_rpm, redline_rad_s, idle_rad_s, rev_limit_rad_s;
    int32_t  clutch_mode;              /* tx+0x50: 0 rigid, 1 friction, 2 friction (shift without opening), 3 open, 4 synced */
    float    clutch_engagement, clutch_position, clutch_target;
    float    throttle;                 /* |throttle| the engine used last substep (0..1) */
    float    shift_timer_s;
    uint8_t  continuous_ratio, shifting, engine_count, pad;
    uint32_t live_targets;             /* G6_DT_* of this vehicle still live */
} g6_dt_reading;

typedef struct g6_dt_targets {
    uint32_t size;                     /* caller sets sizeof(g6_dt_targets) */
    uint32_t set;                      /* G6_DT_*: set or refresh */
    uint32_t clear;                    /* G6_DT_*: drop now (applied before `set`) */
    uint32_t lapse_ms;                 /* 0 = 250; clamped to 50..2000 */
    int32_t  gear;                     /* -1 reverse, 1..N; 0 is refused (neutral = clutch open) */
    float    clutch;                   /* 0 open .. 1 closed */
    uint32_t throttle_mode;
    float    throttle_value, throttle_min, throttle_max;
    uint32_t reverse_clamp;
    float    limiter_rad_s, limiter_band_rad_s;
    uint32_t engine_mode;
    float    engine_rad_s;             /* ABSOLUTE */
    int32_t  engine_match_gear;        /* MATCH_GEAR: gear number (-1, 1..N) */
    float    engine_offset_rad_s;      /* MATCH_GEAR: added to the matched speed */
    float    shift_time_s;             /* 0 < t <= 10 */
} g6_dt_targets;

typedef struct g6_dt_status {
    uint32_t size;
    uint32_t hooks;                    /* 0 off, 1 pending, 2 installing, 3 live, 4 failed, 5 removed */
    uint32_t live_vehicles, lost_restores, faults;
    uint64_t applied_gear, applied_clutch, applied_throttle, applied_engine, applied_shift, upshift_blocked;
    uint64_t unmatched, owner_mismatch;
    char     hook_error[200];
} g6_dt_status;

typedef struct g6_drivetrain_api {
    uint32_t size;                     /* = sizeof(g6_drivetrain_api) */
    uint16_t abi_major, abi_minor;
    /* any thread; script thread recommended (the vehicle source resolves handles there) */
    g6_status (G6_CALL *read)(int32_t vehicle, g6_dt_reading* out);
    g6_status (G6_CALL *set_targets)(int32_t vehicle, const g6_dt_targets* t);
    g6_status (G6_CALL *clear)(int32_t vehicle);
    g6_status (G6_CALL *status)(g6_dt_status* out);
} g6_drivetrain_api;

/* host API 0.x: const g6_drivetrain_api* (G6_CALL *drivetrain)(void);  read through a size-checked getter: */
static inline const g6_drivetrain_api* g6_drivetrain_get(const g6_host_api* api) {
    const g6_drivetrain_api* d;
    if (!api || api->size < offsetof(g6_host_api, drivetrain) + sizeof(api->drivetrain) || !api->drivetrain) return NULL;
    d = api->drivetrain();
    if (!d || d->abi_major != G6_DRIVETRAIN_ABI_MAJOR || d->size < sizeof(g6_drivetrain_api)) return NULL;
    return d;
}
```

### Status codes

| Code | Meaning |
|---|---|
| `G6_OK` | Done. Targets apply once the hooks are live; check `status().hooks`. |
| `G6_E_INVALID_ARG` | One of these: no such vehicle; not the player's vehicle while `player_only` is on; implausible layout; continuous-ratio vehicle; a gear that does not exist; a non-finite value. |
| `G6_E_NOT_IMPLEMENTED` | One of these: the module is not running; a hook the target needs is turned off or failed to install; the module turned itself off after a fault. |
| `G6_E_INTERNAL` | All 8 vehicle slots are live. |

## 3. Units and numbering

- **Engine speed:** rad/s everywhere in the ABI (the game's unit, `eng+0x34`). Reads also give RPM
  (× 60/2π = 9.549296).
- **Limits:** `rev_limit_rad_s = eng+0xd0 × eng+0x70` is the hard ceiling. The game cuts throttle a fraction
  `ecfg+0x24` below it (04 §2). `redline_rad_s` (`eng+0x70`) and `idle_rad_s` (`eng+0x74`) are flagged uncertain.
- **Gear numbers:**
  - `-1` is reverse (index `tx+0xe4`);
  - `1..N` are the forward gears from index `tx+0xe8`;
  - `0` is never a target. There is no neutral gear: neutral is `G6_DT_CLUTCH` with `clutch = 0`, and the gear pin stays
    where it is. An index between reverse and first gear reads as gear `0`; none has been seen.
- **Throttle:** -1..1, as the game's drive input. The engine uses the magnitude.
- **Clutch:** engagement 0 (open) to 1 (closed). It is written to `tx+0x54`, `+0x58` and `+0x60` alike.

## 4. Behaviour per target

| Target | Hook | What happens each substep |
|---|---|---|
| Gear | pre-step (before) and instant-upshift gate | `tx+0xd8 = tx+0xdc = index`. The gearbox clamp (`0x14519a547`) then makes `cc` the pinned gear, and the game runs its own shift: timer, clutch and throttle cut. The instant upshift `0x14519b080` returns "no shift" for this vehicle. The original limits are restored on lapse. |
| Clutch | clutch entry `0x14519c6a0`; mode also set in the pre-step | Mode `tx+0x50 = 1` (restored on lapse). Engagement, position and target are written just before the stick/slip test, so `tx+0x6c` is computed from the mod's value. |
| Throttle | throttle (after) | ABSOLUTE replaces the game's shaped throttle, shift cuts included (use it for a blip). SCALE multiplies it, then clamps to [min, max] (use it for a cut during a shift). |
| Reverse clamp | throttle (after) | A negative throttle becomes 0. FORWARD_GEARS does this outside reverse; ALL_GEARS does it always. This is needed because the drive task turns the brake into negative throttle at low speed, and the engine uses the magnitude. |
| Limiter | throttle (after) | Throttle is 0 from `omega >= limit` until `omega <= limit - band`. It is evaluated per substep. |
| Engine | pre-step (after) | Applied only when the clutch is open: mode 3, or mode 1/2 with engagement ≤ 0.02. Then `eng+0x34 = target`, clamped to [idle, rev limit]. MATCH_GEAR computes the target as wheel ω × \|ratio[gear]\| × final drive + offset. The wheel ω is the engine-side speed the pre-step passes to the throttle function, divided by `tx+0x84`. |
| Shift time | pre-step (before) | While `c4 != cc`, `tx+0x70` is held at 0 until the mod's time has passed, then set to 10000. The gearbox engages on its next pass and zeroes it. |

**A clutch target that is not fully open blocks shifts.** In mode 1 the gearbox engages only when the engagement is
exactly 0.0 (`0x14519a7e9` compares with 0 and takes the "wait" path otherwise), or when the mode is 0 or 2. So a mod
that pins a new gear must set `clutch = 0` for the shift, or drop the clutch target and let the game's auto clutch do it.
The engine target's "open" test is looser (engagement ≤ 0.02) because there it only decides whether the coupling can
still drag the engine.

## 5. Threading rules

- `read`, `set_targets` and `clear` run on the script thread: the vehicle source resolves handles and the player's
  vehicle there. They are safe from any thread as far as the module is concerned. Writers serialise on a spin lock.
- **The physics thread never blocks.** A seqlock read that keeps overlapping a write uses the previous snapshot.
- **The first accepted target installs the hooks on a worker thread.** Each patch suspends the process's other threads
  for about 250 ms (a Toolhelp walk), so a script tick does not wait for it. Targets set before the hooks are live are
  kept and apply once they are.
- `stop()` (runtime teardown) does the following, in order:
  1. drops every target;
  2. waits up to 500 ms for the physics side to restore what it changed;
  3. removes the four patches;
  4. restores what the physics side did not get to, from the stopping thread, after checking the owner.

  Trampolines and detours stay allocated, because the runtime DLL is pinned.
- `tick()` from the script tick frees lapsed slots. A slot whose original values were never restored, because the
  vehicle was not stepped again for 5 s, is dropped and counted in `lost_restores`.

## 6. Hooks

All four sites were confirmed in the disassembly of build 1.0.2.1: the prologue, the register and stack use, and every
caller. Each site's direct callers were enumerated over `.text` (E8/E9) and checked by the test; no absolute pointer
to any site exists in the image. The prologues have no rip-relative operand. Each site needs exactly one signature match
at its RVA, and every pin in `drivetrain_consts.hpp` is checked before any byte is written.

| Hook | Site | Prototype (from the disassembly) | Callers | Default |
|---|---|---|---|---|
| pre-step | `0x14519b420` | `void(ctx*, float input, float brake, u32 flag, u8, float, u8, u8, float dt)` | `0x14026fa7a` (physical), `0x145190ac6` (inactive path) | enabled |
| throttle | `0x14519da80` | `void(tx*, float* throttle, float brake, u32 flag, float omega, float vehOmegaAtEngine, u8 airborne, float omegaNorm, float dt)` | `0x14519b73e` | enabled |
| clutch | `0x14519c6a0` | `void(tx*, float, float, float, float)` | tail jump `0x14519c615` (end of `0x14519c470`) | enabled |
| instant upshift | `0x14519b080` | `bool(tx*, float, float, float, float, u8)` → al | `0x145199df6` | enabled |

### Proposed ini

The proposed ini section for `gta6mod_runtime.ini`:

```ini
[drivetrain]
enable=0              ; until live check 1 passes
hook_prestep=1
hook_throttle=1
hook_clutch=1
hook_upshift=1        ; required when hook_prestep=1 (the gear pin)
player_only=1
lapse_ms=250
```

## 7. Python and Luau names (proposed)

Python (`gta6mod.drivetrain`) and Luau (`g6.drivetrain`) use the same names:

| Call | Returns or does |
|---|---|
| `read(vehicle=0)` | A table or dict of the reading fields above, or `None` / `nil`. |
| `set_gear(gear, lapse_ms=0)` | Sets the gear target. |
| `set_clutch(engagement, lapse_ms=0)` | Sets the clutch target. |
| `set_throttle(value)` | Sets an absolute throttle target. |
| `scale_throttle(scale, lo=-1, hi=1)` | Sets a scaled throttle target. |
| `set_limiter(limit_rad_s, band_rad_s)` and `set_limiter_rpm(limit_rpm, band_rpm)` | Sets the limiter target. |
| `clamp_reverse(mode)` | Mode is `"forward"` or `"all"`. |
| `set_engine(rad_s)` and `set_engine_rpm(rpm)` | Sets an absolute engine speed target. |
| `match_gear(gear, offset_rad_s=0)` | Sets a MATCH_GEAR engine target. |
| `set_shift_time(seconds)` | Sets the shift-time target. |
| `targets(table)` | Sets several targets in one call, mapped to one `set_targets`. |
| `clear(vehicle=0)` | Drops every target of the vehicle. |
| `status()` | Returns the status fields. |

- Each setter refreshes only its own target and takes an optional `vehicle` (default 0 = the player's vehicle).
- Constants: `drivetrain.REVERSE = -1`, `RAD_TO_RPM = 9.549296`.

## 8. Wiring (for the integrator)

1. Compile `src/drivetrain.cpp` into `gta6mod_runtime.dll` (`build.cmd` and the CMake target).
2. In init, after identity: call `drivetrain::resolve_sites(base, size, text_lo, text_hi, sites)`. Log `sites.why`. On
   failure the feature is off and nothing is patched.
3. Implement `drivetrain::VehicleSource` on top of the vehicle-state module:
   - `player_vehicle()` returns the entity the player drives;
   - `vehicle(handle)` maps a script handle;
   - the generation is the handle's reuse counter, or anything that changes when the entity slot is reused.

   The source decides which vehicles are refused, for example aircraft.
4. When `[drivetrain] enable=1`: call `drivetrain::start(sites, &source, cfg, report)`. Call `drivetrain::tick()`
   from the bound script tick, and `drivetrain::stop("teardown")` in `teardown()`, before plugins unload.
5. Add the table to the host API: the `drivetrain` getter, size-checked like `ui`. Then add the Python and Luau
   bindings.

## 9. Unconfirmed until the live checks

- That `[col10]+0x10` (what reads use) is the same object as `[veh_data+0x2a8]` (what the hooks see). If not,
  `status().applied_*` stays 0 while `unmatched` grows.
- The clutch mode meanings, including whether mode 1 is right for every car. Some cars may be mode 0 by default, and
  others 2 or 3.
- The neutral index, and the gear layout of bikes and trucks.
- That the shift timer value 10000 engages on the next pass for every car. Cars with `dcfg+0xb4` set have an extra
  condition (`0x14519ae68`).
- The meaning of the 6th throttle argument used by MATCH_GEAR. An alternative branch at `0x14519bc63` replaces it with
  ratio × k × \|input\|.
- What `tx+0x80` does. The instant upshift writes it on paths that do not fire, and the gate leaves it untouched while a
  gear target lives.
- The number of substeps per frame and the physics thread's order against the script tick.
- What the pre-step skips. When no driven wheel passes its test (`0x14519b58c jle 0x14519bbdd`; the meaning of the
  test, `[wheel+0x1188]+8 > 0`, is unknown), the pre-step skips the throttle and clutch calls and the engine
  pre-integration. On those substeps only the clutch mode, the gear pin, the shift timer and the engine target apply.

### Live checks, in order

1. **Hooks reach the player's car.** Use `enable=1` with a no-op target: throttle SCALE 1.0 with [-1, 1].
   - `applied_throttle` must rise and `owner_mismatch` must stay 0. This proves `[veh_data+0x2a8]` is
     `col10 + 0x10`.
   - `read()` must agree with the RPM native `D814232339602F53` (× 9.549296).
   - Gear and target gear must step through one automatic shift.
2. **Clutch modes in the field.** Read `clutch_mode` and the gear layout (`gear_count`, `reverse_index`,
   `first_forward_index`, the ratios) for a sports car, a muscle car, a truck and a bike.
3. **Gear pin.** Pin gear 2, then drive to the limiter.
   - There must be no automatic shift, and `upshift_blocked` must rise if the instant-upshift gate is open for the player.
   - Let the target lapse: `min_gear_index` and `max_gear_index` must return to their old values.
4. **Clutch.**
   - At 0 with throttle, the engine revs and no drive torque reaches the wheels (neutral revving).
   - At 0.5 it slips.
   - On lapse the mode returns to its old value.
5. **Shift time.** Pin a new gear with clutch 0 and a shift time of 0.05 s, and log `shift_timer_s`, the gear and the
   target gear per tick. Repeat on a car whose `dcfg+0xb4` is set, if one exists.
6. **Throttle.** Check three things:
   - the ABSOLUTE blip with the clutch open;
   - the limiter saw-tooth in an RPM trace;
   - REVERSE_CLAMP: hold the brake in 1st at a standstill; the car must not creep forward.
7. **Engine.**
   - ABSOLUTE with the clutch open.
   - MATCH_GEAR on a downshift: compare the engine speed just before and just after the engage.
8. **Teardown.** Stop the runtime with targets live. The clutch mode and the gear limits must be restored. Check the
   log line `stopped (...): n original(s) restored`.
9. **Timing.** Count pre-step calls per script tick (substeps per frame), and record the physics thread id.
