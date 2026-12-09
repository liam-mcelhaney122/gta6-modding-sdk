# ABI: `g6_vehicle_state_api` (wired in API 0.6)

Status: **wired** (API 0.6, `feat/abi-0.6-vehicle`). The reference for mods is [vehicle.md](vehicle.md); this page
keeps the design notes. Differences from the proposal below: the Python module is `gta6mod.vehicle` (with
`player.vehicle_state()` in the script layer) and the Luau module `@gta6/vehicle` (with `game.player.vehicleState()`);
the mock backend is wired (`runtime/src/g6_vehicle_sim.h`, "Mock car" in vehicle.md). Offsets and evidence:
`findings/vehicle/05_player_vehicle_state.md`.

Nothing here has run in the game.

## C table

Follows the UI table pattern: a getter on `g6_host_api`, a table that starts with `size` and an ABI major, and an
inline accessor that checks both before use.

```c
/* gta6mod.h, API 0.6 (or whatever minor follows 0.5) */
#define G6_VEHICLE_ABI_MAJOR 1

typedef enum g6_vehicle_seat {
    G6_SEAT_NONE = 0,            /* on foot, not in play, unknown, or the runtime does not support this build */
    G6_SEAT_DRIVER = 1,
    G6_SEAT_AIRCRAFT_PILOT = 2,  /* driver seat of a model of vehicle type 1 (plane) or 5 (helicopter) */
    G6_SEAT_PASSENGER = 3
} g6_vehicle_seat;

typedef struct g6_vehicle_state {
    uint32_t size;               /* = sizeof(g6_vehicle_state), set by the caller */
    uint8_t  bound;              /* 1 = the runtime recognised build 1.0.2.1 and the readers are active */
    uint8_t  in_play;
    uint8_t  aircraft;
    uint8_t  cinematic;
    int32_t  seat;               /* g6_vehicle_seat */
    int32_t  why;                /* reason code below; 0 = ok */
    uint32_t vehicle_type;       /* model info +0x1dc; 0xffffffff = not read */
    uint64_t vehicle;            /* opaque id of the vehicle (its address); 0 = none. Compare it, do not dereference. */
} g6_vehicle_state;

typedef struct g6_vehicle_state_api {
    uint32_t size;               /* = sizeof(g6_vehicle_state_api) */
    uint16_t abi_major;          /* G6_VEHICLE_ABI_MAJOR */
    uint16_t abi_minor;

    /* All functions: any thread, no natives, no locks, no allocation, never fault (reads are SEH-guarded). */
    int32_t  (G6_CALL *in_play)(void);                     /* 1 = in play */
    int32_t  (G6_CALL *seat)(void);                        /* g6_vehicle_seat */
    uint64_t (G6_CALL *player_vehicle)(void);              /* 0 = on foot or unknown; independent of pause */
    int32_t  (G6_CALL *vehicle_is_aircraft)(uint64_t vehicle);
    int32_t  (G6_CALL *cinematic_camera_active)(void);     /* 0 when not in play */
    g6_status (G6_CALL *read)(g6_vehicle_state* out);       /* one pass; G6_E_BAD_ARG if out->size is too small */
} g6_vehicle_state_api;

/* g6_host_api gains, after `ui` (and after whatever API 0.5 appends): */
/*     const g6_vehicle_state_api* (G6_CALL *vehicle_state)(void);   never NULL in a runtime of that minor */

static inline const g6_vehicle_state_api* g6_vehicle_state_get(const g6_host_api* api) {
    const g6_vehicle_state_api* v;
    if (!api || api->size < offsetof(g6_host_api, vehicle_state) + sizeof(api->vehicle_state) || !api->vehicle_state)
        return NULL;
    v = api->vehicle_state();
    if (!v || v->abi_major != G6_VEHICLE_ABI_MAJOR || v->size < sizeof(g6_vehicle_state_api)) return NULL;
    return v;
}
```

`read` copies `min(out->size, sizeof(g6_vehicle_state))` bytes and leaves `out->size` as the caller set it, so an
older plugin with a shorter struct still works. `vehicle` is a `uint64_t`, not a pointer type, on purpose: plugins
compare it frame to frame; the runtime owns the meaning.

The runtime side is a thin adapter over `g6rt::vehicle` (`Seat` and `Why` already have the numbers below). Binding:
right after identity accepts the build, `runtime.cpp` calls
`g6rt::vehicle::bind(gm.base, gm.size, m::kGameBuild)`; on teardown `unbind()`. On any other build `bind` refuses and
every call answers none / 0 / false with `why = 1`.

### Reason codes (`why`)

| code | name | meaning |
|---:|---|---|
| 0 | ok | |
| 1 | unbound | readers not bound (unsupported build, or the runtime refused) |
| 2 | frontend | front-end byte set (only if its gate is turned on; off on 1.0.2.1) |
| 3 | game_paused | SET_GAME_PAUSED state `0x14abbe2e0` |
| 4 | second_pause | `0x14abbe2e1` |
| 5 | pause_tokens | `0x147446278` != 0 |
| 6 | map_open | reported by a map hook (none exists yet) |
| 7 | no_player | local player pointer is 0 (front end, loading) |
| 8 | bad_player | local player unreadable or not a ped |
| 9 | on_foot | |
| 10 | bad_ecs | ped component tables unreadable or implausible |
| 11 | bad_vehicle | vehicle pointer unreadable or not a vehicle |
| 12 | driver_unknown | in a vehicle, but the seat component or ped pool could not be read: `seat` answers none |

## Python and Luau names

Python, new module `gta6mod.game.vehicle_state` (re-exported as `gta6mod.game.vehicle_state`):

| Python | returns |
|---|---|
| `vehicle_state.in_play()` | `bool` |
| `vehicle_state.seat()` | `Seat` (`enum.IntEnum`: `NONE`, `DRIVER`, `AIRCRAFT_PILOT`, `PASSENGER`) |
| `vehicle_state.player_vehicle_id()` | `int` (0 = none); named `_id` so nobody mistakes it for an `Entity` |
| `vehicle_state.is_aircraft(vehicle_id)` | `bool` |
| `vehicle_state.cinematic_camera_active()` | `bool` |
| `vehicle_state.read()` | `VehicleState` dataclass with the struct fields and `why` as `Why` (`enum.IntEnum`) |

Luau, a `vehicle_state` table next to `ui` (types in `sdk/luau/types/vehicle_state.luau`):

| Luau | returns |
|---|---|
| `vehicle_state.inPlay()` | `boolean` |
| `vehicle_state.seat()` | `"none" \| "driver" \| "aircraft_pilot" \| "passenger"` |
| `vehicle_state.playerVehicleId()` | `number` (0 = none; a double holds a user-mode address exactly, below 2^53) |
| `vehicle_state.isAircraft(id)` | `boolean` |
| `vehicle_state.cinematicCameraActive()` | `boolean` |
| `vehicle_state.read()` | table `{ bound, inPlay, seat, aircraft, cinematic, vehicleType, vehicleId, why }` (`why` as the name string) |

Both bindings call the C table only. They must not turn the id into an `Entity`/handle: an entity handle needs a
native call on the script thread (GET_VEHICLE_PED_IS_USING), which is the existing `player.vehicle()` path.

## Threading

- **Safe on any thread**: every function in the table. They read memory only, through SEH-guarded single loads
  (aligned 2/4/8-byte reads are not torn), take no lock, call no native and allocate nothing. Hooks on game threads,
  the render thread (UI callbacks) and the plugin's own polling threads may call them.
- **A guard page is put back**: if a stray pointer lands on a thread's stack guard page, the read fails and the
  runtime re-arms `PAGE_GUARD` on that page.
- **Not a snapshot**: the game thread writes the state while it is read. One `read()` is one pass, but its fields can
  straddle a game frame. Expect a frame or two of `passenger` / `on_foot` while getting in or out.
- **The vehicle id can die**: right after it is returned the vehicle can be deleted and its pool slot reused. Use it
  as a value to compare (did the player change vehicle?), not as an address to read.
- **Cost**: `seat()` and `read()` do about 40 guarded loads (one pass of the chain); `in_play()` 6;
  `cinematic_camera_active()` 10. Calling them every frame from a hook is fine; the SEH frame costs nothing unless a
  read faults.
- **Python and Luau** add their own rules: the Python host holds the GIL, so a call from a Python thread is safe but
  runs under the GIL; Luau calls happen on the Luau host's thread. Neither needs the script thread for these calls.

## Mock backend

Not wired. `runtime/src/mock_backend.c` and `mock_world.cpp` would need a `g6_vehicle_state_api` built from the mock
world's player (in vehicle or not, seat index) once the table exists in `gta6mod.h`. That is a small adapter, but it
touches the host API table, so it waits for the merge. The offline coverage until then is
`sdk/runtime/loader/tests/vehicle_state_test.cpp` (fake 1.0.2.1 image arena).

## Plan after the merge

1. Append `vehicle_state` to `g6_host_api` (next minor) and add the types above to `gta6mod.h`.
2. Runtime: bind after identity, the adapter table, `get_build_info` unchanged.
3. Mock backend: the adapter over the mock world; mock test cases for on foot / driver / passenger / paused.
4. Python and Luau modules as named above; the controls / keyboard mod reads `seat()` from its input hook.
