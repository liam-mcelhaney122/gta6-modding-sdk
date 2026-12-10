# Script layer plan: clean names and helpers

Branch `feature/sdk-script-layer`. This adds two layers on top of the generated natives, so a mod can say
`player.ped().health = 200` instead of
`N.ENTITY.SET_ENTITY_HEALTH(N.PLAYER.PLAYER_PED_ID_0EE0(), 200, 0, 0, 0)`.

```
mods ─────────────► gta6mod.game  /  @gta6/game        hand-written helpers (this plan, phase 1)
                        │
                        ▼
                    gta6mod.game.names  /  @gta6/names  GENERATED clean names (gen_names.py)
                        │
                        ▼
                    gta6mod.natives  /  @gta6/natives   GENERATED raw wrappers (gen_bindings.py, unchanged)
                        │
                        ▼
                    runtime (mock, C ABI, in-game)      unchanged
```

Nothing below the clean-name layer changes. Status checks (`verified` / `observed` / `unverified`), the
signature strings and the marshalling stay exactly as they are, so a helper is refused by a real backend
for the same reason the raw native would be.

## Problems with the raw surface

1. **Duplicate names with different hashes.** The seed table holds GTA V hashes (`unverified`, not in the
   GTA VI handler table). The real GTA VI handler, matched by exact hash to an RDR2 nativedb name, then gets a
   hash-fragment suffix: `PLAYER_PED_ID` (GTA V guess) versus `PLAYER_PED_ID_0EE0` (observed in 1.0.2.1).
   The plain name is the worse choice, and nothing tells a script author that.
2. **Redundant tokens.** `ENTITY.GET_ENTITY_COORDS`, `PLAYER.GET_PLAYER_WANTED_LEVEL`.
3. **Leading underscores** on community-named natives (`MAP._GET_WAYPOINT_COORDS`).
4. **Filler arguments** (`SET_ENTITY_HEALTH(entity, amount, killer, a5, a6)`), raw out-param tuples, 16-byte
   entity handles as bare ints or buffers, and model streaming loops that every mod rewrites.
5. **No mod structure.** Every mod hand-writes the poll loop, key edge detection, toggles and timers.

## Layer 1: clean names (generated)

`sdk/generators/gen_names.py` reads `sdk/data/generated/natives.index.json` and writes
`sdk/python/gta6mod/game/names.py` and `sdk/luau/lib/names.luau`. The output is plain aliases to the raw
wrappers, so there is no second call path.

Rules, applied in this order:

| Step | Rule | Example |
|---|---|---|
| skip | unnamed natives (`N_<hash>`, or a name that is only a hash such as `_0x0CB3…`) stay raw-only | `N.RAW.N_…` |
| group | the same base name in one namespace (after dropping a leading `_` and a `_XXXX` suffix that equals the hash's last 4 hex digits) is one group | `GET_ENTITY_COORDS`, `GET_ENTITY_COORDS_F44D` |
| pick | the group's best member gets the clean name: highest status (`verified` > `observed` > `unverified`), then no suffix, then lowest hash | `F44D` (observed) wins over the seed |
| others | every other member keeps a clean name with `_<last 4 hex of its hash>` | `get_coords_0d5a` |
| strip | drop the namespace word when it is the first token or directly follows the first token | `GET_ENTITY_COORDS` → `get_coords`, `PLAYER_PED_ID` → `ped_id` |
| keep | do not strip when that empties the name, makes it start with a digit, makes it a keyword, or collides | `PED.IS_PED_RAGDOLL` → `is_ragdoll`, collision → full name |
| case | namespace lower case; Python names `snake_case`, Luau names `camelCase` | `entity.get_coords` / `entity.getCoords` |

`names.RAW_TO_CLEAN` (Python) maps `"ENTITY.GET_ENTITY_COORDS_F44D"` to `"entity.get_coords"` for search and
docs. The generator is deterministic, and a test fails when the committed output is stale.

## Layer 2: helpers (hand-written)

`sdk/python/gta6mod/game/` and `sdk/luau/lib/game.luau`. Every helper calls the clean names, never a hash,
so a re-db update that verifies or renames a native changes nothing here.

| Area | Python | Luau |
|---|---|---|
| mod structure | `m = Mod("name")`, `@m.loop`, `@m.every(ms, when=toggle)`, `@m.on_key(key, mods=)`, `@m.on_release(key, mods=, max_ms=)`, `@m.on_hold(key, ms, mods=, repeat_ms=)`, `m.block(*actions, when=)`, `t = m.toggle(key, label, mods=)` with `@t.on_enable` / `@t.on_disable`, `@m.on_stop`, `m.log/warn/error`, `m.stop()` | `local m = game.mod("name")`, `m.loop(fn)`, `m.every(ms, fn, toggle?)`, `m.onKey(key, fn, opts?)`, `m.onRelease(key, fn, opts?)`, `m.onHold(key, ms, fn, opts?)`, `m.block(actions, opts?)`, `t = m.toggle(key, label?, opts?)` with `t.onEnable(fn)` / `t.onDisable(fn)`, `m.onStop(fn)`, `m.log/warn/error`, `m.stop()` |
| timing | `wait(ms)`, `now()`, `log(msg, level, source)` | `game.wait(ms)`, `game.now()`, `game.log(msg, level?, source?)` |
| player | `player.ped()`, `.id()`, `.position()`, `.teleport(pos, heading=None, with_vehicle=True)`, `.vehicle()`, `.wanted_level()`, `.clear_wanted()`, `.max_wanted()`, `.set_max_wanted(n)` | same in camelCase |
| entities | `Entity`, `Ped`, `Vehicle`; properties `exists`, `position`, `heading`, `health`, `max_health`, `is_dead`, `speed`, `forward`, `model`, `visible` (position, heading, health and visible are settable); methods `heal`, `set_invincible`, `freeze`, `set_velocity`, `offset(x, y, z)`, `distance_to`, `delete()`, `release()` | same objects; reads are methods (`ped:health()`), writes are `set…` methods; `ent:delete()`, `ent:release()` |
| peds | `set_can_ragdoll`, `vehicle()`, `in_vehicle()`, `put_into(vehicle, seat=SEAT_DRIVER)` | same |
| vehicles | `Vehicle.spawn(model, pos, heading, timeout_ms)` (generator), `repair()` | `game.Vehicle.spawn(...)` (blocks the calling script with `wait`) |
| streaming | `models.hash_of` (64-bit model key, `int`), `.is_valid`, `.request(model, timeout_ms)` (generator), `.release(model)` | `game.models.hashOf` (64-bit model key as a `"0x"` + 16 hex string) `/isValid/request/release` |
| world | `world.waypoint()`, `.ground_z(x, y)`, `.find_ground(x, y, timeout_ms)` (generator), `.request_collision(pos)`, `.set_time_scale(s)` | same |
| clock | `clock.time()`, `clock.set_time(h, m, s)`, `clock.add(h, m, s)`, `clock.pause(on)` | same |
| registry | `registry.ped(id)`, `.vehicle`, `.train`, `.prop`, `.pickup`, `.weapon_pickup`, `.perschar_ped`, `.perschar`, `.volume`, `.scenario_point` (below) | `game.registry.ped(id)`, `.vehicle`, `.train`, `.prop`, `.pickup`, `.weaponPickup`, `.perscharPed`, `.perschar`, `.volume`, `.scenarioPoint` |
| 2D drawing | `draw.rect(x, y, w, h, color, heading=0.0, p0=0)`, `draw.sprite_with_uv(dict_raw, name_raw, x, y, w, h, color, uv, heading=0.0)` | `game.draw.rect(x, y, w, h, color, heading?, p0?)`, `game.draw.spriteWithUv(...)` |
| objective (HUD) | `ui.objective(text, ms)`, `ui.clear_objective()`, `ui.objective_displayed()` (`gta6mod.ui`) | `ui.objective`, `ui.clearObjective`, `ui.objectiveDisplayed` (`@gta6/ui`) |
| busy spinner (HUD) | `ui.busy_spinner(text)`, `ui.busy_spinner_off()`, `ui.busy_spinner_is_on()` | `ui.busySpinner`, `ui.busySpinnerOff`, `ui.busySpinnerIsOn` |
| UI values ([datastore.md](datastore.md)) | `gta6mod.datastore`: `container(name)`, `.add_int/add_float/add_bool`, `entry.set(v)`, `.remove()` | `@gta6/datastore`: `container(name)`, `:addInt/addFloat/addBool`, `entry:set(v)`, `:remove()` |
| hashed names | `hash_of(name_or_hash)`, `Ped.set_blackboard_hash(var, value, remove_timer)`, `Ped.task_react(to, coords, reaction, p6, p7, p8)`, `Entity.decor_set_string(name, value)`, `decor.register(name, type)`, `player.set_wanted(n)`, `world.add_relationship_group(name)`, `world.remove_relationship_group(group)` | `game.hashOf`, `ped:setBlackboardHash`, `ped:taskReact`, `ent:decorSetString`, `game.decor.register`, `player.setWanted`, `world.addRelationshipGroup`, `world.removeRelationshipGroup` |
| input | `controls.just_pressed(action, pad)`, `.pressed`, `.just_released`, `.released`, `.normal`, `.disable`, `.enable`; actions `Control.*`, groups `ControlGroup.*` (`gta6mod.controls`, [reference](api/controls.md)) | same; tables in `@gta6/controls`, re-exported as `game.Control` / `game.ControlGroup` |
| mod input ([input.md](input.md)) | `a = m.action(name, default=Pad.RB, key=Key["2"], analog=)`, `@m.on_action(a, on=, ms=, repeat_ms=, max_ms=)`, `m.claim(*actions, when=)`, `m.inject(buttons=, lt=, ...)`; tokens `Pad`, `Key`, `chord`, `threshold`, `PadBit` | `m.action(name, opts)`, `m.onAction(a, fn, opts)`, `m.claim(list, opts)`, `m.inject(state)`; `game.Pad`, `game.Key`, `game.chord`, `game.threshold`, `game.PadBit`, `game.input` |
| vehicle and drivetrain ([vehicle.md](vehicle.md)) | `player.vehicle_state()`, `gta6mod.vehicle` (`state`, `seat`, `player_vehicle_id`, `drivetrain.read/set_*`), holds `m.drivetrain()`, `player.drivetrain()`, `Vehicle.drivetrain` (`set_gear`, `set_clutch`, ..., `release`), `vibrate(ms, strength)` | `game.player.vehicleState()`, `@gta6/vehicle`, `@gta6/drivetrain` (`read`, `setGear`, ...), holds `m.drivetrain()`, `game.player.drivetrain()`, `veh:drivetrain()` (`h:setGear`, ..., `h:release`), `game.vibrate(ms, strength)` |
| races ([race.md](race.md)) | `route.Recording`, `ai.*` (drive tasks), `blip.Blip`, `gta6mod.race` (pure progress) | `game.route`, `game.ai`, `game.blip`, `@gta6/race` |
| status opt-in ([race.md](race.md)) | `m.allow_observed(*natives)` | `m.allowObserved(...)`; runner `--strict-status` |
| offline | `gta6mod.scenario` (timed mock events), `script.reset()`, `MockBackend(quiet=True).logs` | `g6_luau_runner` flags |

Two language rules:

- **Python** waits with generators, so anything that waits is `yield from helper(...)`. A plain function
  is called once per tick. `Mod.on_key`, `on_release` and `on_hold` handlers may be plain functions or generators.
- **Luau** waits by yielding the script's coroutine, so helpers that wait (`models.request`,
  `Vehicle.spawn`) just block the calling script.

`Mod` rules, the same in both languages:

- One input script per mod polls every binding each frame. A key handler that waits (a Python generator;
  any Luau handler except a toggle flip) runs as its own script `<mod>.keyN`, so it never delays other
  bindings. A binding whose handler is still running does not fire.
- Hotkeys (`gta6mod/game/hotkeys.py`, `@gta6/hotkeys`; the same rules in both): a **press** binding fires
  when the action is just pressed; a **release** binding when it is just released, and with `max_ms` /
  `maxMs` only after a press at most that long (a tap) that the mod saw; a **hold** binding once the action
  has been held `ms` since a press the mod saw, then every `repeat_ms` / `repeatMs` while still held. An
  action already held when the mod starts counts only from its next press. Every binding takes modifier
  actions (`mods`) that must be held at that moment. **The most specific chord wins**: of the bindings of
  one kind on one action that fire on a tick, one whose modifiers are a strict subset of another's is
  dropped, and a press that fired a chord also suppresses release and hold bindings of that action with
  fewer modifiers until it is released (so `SPRINT`+`CONTEXT` is not also a tap of `CONTEXT`). Pressing the
  modifier after the key is not a chord.
- `block` disables its actions (`DISABLE_CONTROL_ACTION`, related actions off) every tick while `when` is
  on (a toggle, a function, or none for always), after the mod's bindings have been read that tick. It stops
  with the mod; nothing is re-enabled, because a disable lasts one frame. That other scripts and the game
  then see the action as disabled for the rest of the frame is GTA V behaviour, not verified on GTA VI.
- `stop()` first cancels every script of the mod: a suspended handler never resumes (Python closes the
  generator; Luau uses the host's `script.cancel`), and a model request it was waiting on is released.
  Then it turns toggles off and runs `on_stop` handlers. Each callback runs even if an earlier one
  raised; failures are logged as `stop: cleanup failed: <error>` and returned. Called from one of the
  mod's own scripts, that script ends at its next wait.
- `models.request` releases its request again when it times out.
- **Stop event.** The host calls `stop()` itself when it unloads the scripts: Python `Scheduler.stop()` /
  `script.shutdown()` (raised by `python -m gta6mod run` when the run ends), Luau `g6_luau_stop` (the Luau
  plugin's `g6_plugin_stop` export, and `g6_luau_destroy` when it was not raised). Every `Mod` / `game.mod`
  registers its `stop()` there when it is created (`Scheduler.on_stop`, `@gta6/script.onStop`). Stop handlers run
  once each, in registration order, then every script still alive is cancelled. The in-game runtime calls
  `g6_plugin_stop` on the game script thread before `g6_plugin_unload` (`gta6mod.h`, API 0.2), so toggle cleanup
  can still call natives; without a script tick within 1 s it calls it from the shutdown thread, where natives are
  refused.

## Helpers for natives named or retyped after phase 1

Added for the natives that findings/phase5/32 (registry, SET_PLAYER_WANTED_LEVEL, ADD_RELATIONSHIP_GROUP), 34 (draw
builder, compare-proven `Hash` keys), 36 (traced consumers), 37 (script text objects) and 38 (`Hash` by script
evidence, `_UILOG_IS_CACHED_OBJECTIVE_DISPLAYED`) named or retyped. Every one is **unverified live**: the natives
are `observed`, so real backends refuse them without `allow_unverified`, exactly as the raw wrappers. Arguments
whose meaning is unknown are passed unchanged under an honest name (`p0`, `p6`, `texture_dict_raw`,
`remove_timer`, `decor_type`). A name argument goes through `hash_of` / `game.hashOf`: a string is joaat-ed
lower-cased like GET_HASH_KEY, a number is the hash itself (pass the number for a case-sensitive key).

| Helper (Python / Luau) | Native(s) | Confidence | What the evidence supports, and what not |
|---|---|---|---|
| `registry.*` / `game.registry.*` | the ten `_GET_REGISTERED_*` | name high | A 32-bit id resolved in the running script's scope; a typed builder returns the member's 16-byte handle only for a matching type tag, otherwise null (returned as None / nil). `ped` also takes a perschar member (its ped). `perschar` and `scenario_point` return the raw 16-byte handle (not entities); `volume` returns the 32-bit handle, None for -1. **The id's meaning is unknown**, so it is an int only; a string is refused, not hashed. |
| `draw.rect` / `game.draw.rect` | `_DRAW_RECT` | medium | Centre x/y, width, height and four 0..255 colour ints reach the 2D draw builder `0x143c34710`; items come from a per-frame buffer (draw every tick). Unknown: coordinate units, the `heading` float's effect, the colour order (nativedb's), and `p0` (mapped through an 8-entry table, stored only when non-zero; default 0). |
| `draw.sprite_with_uv` / `game.draw.spriteWithUv` | `_DRAW_SPRITE_WITH_UV` | medium | As `rect`, plus two UV pairs (u1, v1, u2, v2). The two 64-bit texture arguments are passed raw: whether they are string objects or keys is not established, so no name-based form exists yet. |
| `ui.objective_displayed` / `ui.objectiveDisplayed` | `_UILOG_IS_CACHED_OBJECTIVE_DISPLAYED` | medium | True while the objective manager's flag is set and its text is not empty; the flag clears when PRINT's display time runs out (per-frame countdown) or on CLEAR. Whether the text is drawn is G-087. `ui.objective` / `clear_objective` (G-120) are unchanged. |
| `ui.busy_spinner` / `ui.busySpinner`, `busy_spinner_off`, `busy_spinner_is_on` | `_BUSYSPINNER_SET_TEXT`, `BUSYSPINNER_OFF`, `BUSYSPINNER_IS_ON` | read in the handlers (findings 43 §1) | SET turns slot 8 of the loading-indicator manager `[0x1478aef10]` on at once and copies at most 127 bytes of the String (a cut UTF-8 sequence is dropped); OFF clears the slot; IS_ON reads its bit. Whether and where it is drawn is G-087. |
| `datastore.*` / `@gta6/datastore` | `_DATABINDING_ADD_DATA_*`, `_DATABINDING_WRITE_DATA_*`, `_DATABINDING_REMOVE_DATA_ENTRY` | medium | Case-sensitive keys, path 0 for top-level containers, adds cached per key; adds return 0 while the script datastore is closed. Live display unproven (G-121, [datastore.md](datastore.md)). |
| `player.set_wanted` / `player.setWanted` | `SET_PLAYER_WANTED_LEVEL` | medium | Takes the player ped (G-090), requests the level with three fixed flags of unknown meaning; 0 takes the clear path. Same-frame application and the max-level cap are not established. |
| `Ped.set_blackboard_hash` / `ped:setBlackboardHash` | `_SET_PED_BLACKBOARD_HASH` | param: script evidence | Same handler code as the int setter, key tagged bit 33; the value is a hash (203 wrapped constants). No getter: `_GET_PED_BLACKBOARD_HASH`'s tag was not decoded. `remove_timer` raw. |
| `Entity.decor_set_string` / `ent:decorSetString`, `decor.register` / `game.decor.register` | `DECOR_SET_STRING`, `DECOR_REGISTER` | keys compare-proven, value script evidence | The value is stored only into a decorator entry of type 4; which `decor_type` makes that entry is not established. |
| `Ped.task_react` / `ped:taskReact` | `TASK_REACT` | param: script evidence | The handler builds a task and copies the reaction key into it; reaction keys are shared with TASK_COWER and the emotional-preset natives. `p6`, `p7`, `p8` raw; accepted reactions unknown. |
| `world.add_relationship_group` / `world.addRelationshipGroup`, `remove_relationship_group` | `ADD_RELATIONSHIP_GROUP`, `REMOVE_RELATIONSHIP_GROUP` | medium | Finds or creates the group by a 32-bit hash (GTA V took a string), writes the group hash back (returned; None / nil when the native returns false, as for 0), and ties it to the calling script's resources. |

Not wrapped, on purpose: `USE_PARTICLE_FX_ASSET` (in 1.0.2.1 its handler only stores a value that readers test for
zero, findings/phase5/36 §3, so a "use this asset" helper would claim behaviour the code does not show) and
`_ANIMPOSTFX_STOP_TAG` (typed `Hash` from 3 sites; the consumer of the command it queues was not found). Both
clean names (`names.graphics.use_particle_fx_asset`, `names.graphics.animpostfx_stop_tag`) already take a name or a
hash. The script String (`S`) natives take a `str` directly through their generated wrapper, so no helper adds
anything there (`_BUSYSPINNER_SET_TEXT`; `START_SCRIPT_FIRE` has unknown slots).

Entity wrappers hold the 16-byte handle unchanged (Python int, Luau buffer). They never build or modify a
handle themselves. A wrapper whose handle is 0 (`lo == 0`) is falsy in Python (`if not veh:`), and `isValid()` in Luau.
`delete()` (DELETE_ENTITY) and `release()` (SET_ENTITY_AS_NO_LONGER_NEEDED) pass the handle through the in/out
code `X` and store what the game wrote back, so the wrapper turns invalid when the game cleared the handle.

## Mock world (offline)

The mods run offline in both mocks, which implement the same fake semantics:

- the **observed** hash of every seed native the mocks already implemented, next to the old seed hash;
- invincibility, health and max health, ragdoll and freeze flags, velocity, model, forward vector and
  entity offsets;
- wanted level and max wanted level (default 5);
- a waypoint, a collision request that loads after 100 ms, and flat ground at z = 12 that the ground probe
  finds only once collision is loaded;
- peds in vehicles (seat ignored), vehicle repair, vehicle health 1000;
- a game clock starting at 12:00:00, `ADD_TO_CLOCK_TIME`, `PAUSE_CLOCK`, and the time scale.

Mock semantics, identical in `runtime/mock.py` and `runtime/src/mock_world.cpp` (used by `g6_luau_runner` and the Python host test `g6_python_test`):

- Player ped handle `0x100` (hi = 0) at (-1000, -2000, 15), heading 0, health 200, max 200. New
  vehicles get the next handle, health 1000, max 1000. Every entity starts visible, not invincible,
  ragdoll allowed, not frozen, velocity 0.
- Forward vector for heading `h` degrees: `(-sin h, cos h, 0)`; right: `(cos h, sin h, 0)`.
  `GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(e, (x, y, z))` = `pos + right·x + forward·y + (0,0,z)`.
- Vector parameters arrive in the GTA VI layout their signature gives (`native-signatures.md`): the packed
  `w` form (two slots) for `SET_ENTITY_COORDS`, `SET_ENTITY_VELOCITY`, `GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS`,
  `REQUEST_COLLISION_AT_COORD` and `GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD`; three float slots only for the seed
  `CREATE_VEHICLE`, whose layout is unconfirmed. A `Vector3*` out-param must be 16-byte aligned; the mocks refuse
  (Python) or log an error for (Luau runner) a misaligned one.
- `SET_ENTITY_HEALTH` clamps to `[0, max]`. `IS_ENTITY_DEAD` is `health <= 0`. `GET_ENTITY_SPEED` is the
  length of the velocity. `IS_MODEL_VALID` is true for any non-zero hash.
- `SET_PED_INTO_VEHICLE` records the ped's vehicle and moves the ped to the vehicle's position.
- Entities created by a script (vehicles from the create native) are script-owned; the player ped is not.
  `DELETE_ENTITY` / `_PED` / `_VEHICLE` / `_OBJECT` remove a script-owned entity (and take peds out of it) and
  always write a zero handle back. `SET_*_AS_NO_LONGER_NEEDED` clears the script ownership and writes a zero handle
  back only for a script-owned entity; otherwise the handle is left as it was.
  `SET_ENTITY_COORDS` on a vehicle also moves the peds in it. `SET_VEHICLE_FIXED` sets health to max.
- `REQUEST_COLLISION_AT_COORD((x, y, z))` marks the cell `(round(x), round(y))` (half away from zero) loaded 100 ms after the first
  request. `GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD((x, y, z))` returns true, ground 12.0 and normal (0, 0, 1)
  only when that cell is loaded and `z > 12`; otherwise false, 0 and (0, 0, 0).
- Wanted level starts 0, max 5. `SET_MAX_WANTED_LEVEL(n)` stores `n` and lowers the current level to at
  most `n`. `GET_PLAYER_WANTED_LEVEL` and `CLEAR_PLAYER_WANTED_LEVEL` take the player ped (2 slots): for any
  other handle they read 0 and clear nothing, as the game's null ped does. `PLAYER_ID` and `GET_PLAYER_INDEX`
  return 0.
- Scenario points (`h`, 16-byte non-entity handles): `_GET_REGISTERED_SCENARIO_POINT(id)` returns
  lo = `0x5C00000000000000 | id`, hi = `0x5C5C` for a non-zero id and 16 zero bytes for 0.
  `DOES_SCENARIO_POINT_EXIST(point)` is true only for such a handle with both halves intact.
- Script entity registry (both mocks, same table): id `0xA001` ped (entity `0x2001`), `0xA002` vehicle (`0x2002`),
  `0xA003` prop, `0xA004` pickup, `0xA005` weaponpickup (`0x2003`-`0x2005`, objects), `0xA006` train (`0x2006`,
  a vehicle), `0xA007` perschar (ped `0x2007`; perschar handle lo = `0x9C00000000000000 | id`, hi = `0x9C9C`),
  `0xA008` volume (handle 8). A lookup returns the member only for its own type (the ped lookup also for the
  perschar, returning its ped); anything else gives a null handle or volume -1. Entities are created on their first
  lookup (not script-owned, at the origin, heading 0, model joaat of the tag, health 1000 vehicle / 200 otherwise).
- `_DRAW_RECT` / `_DRAW_SPRITE_WITH_UV` clamp colours to 0..255 and log `draw rect X Y W H heading HD rgba R G B A
  p0 P0` / `draw sprite 0xDICT 0xNAME X Y W H heading HD rgba R G B A uv U1 V1 U2 V2` (`%.3f`, heading `%.1f`)
  whenever the item differs from the last one of its kind logged.
- Objective: PRINT(ms) on a non-empty text sets the display flag and a display time of `ms` game ms (negative: no
  timeout, a mock assumption); SET while displayed restarts it at 7500 ms (findings 35 §5); CLEAR clears text and
  flag. `_UILOG_IS_CACHED_OBJECTIVE_DISPLAYED` = text not empty, flag set, time left.
- `SET_PLAYER_WANTED_LEVEL` (player ped only) sets the level (at least 0; the max is not applied).
  `_SET_PED_BLACKBOARD_HASH` stores and logs `blackboard hash on 0xPED: 0xVAR = 0xVALUE (remove timer T)` for a
  ped. `DECOR_REGISTER` records the type; `DECOR_SET_STRING` returns true, stores and logs `decor string on 0xENT:
  0xNAME = 0xVALUE` only for an existing entity and a decorator registered with type 4 (that the registered type
  is the checked field is a mock assumption). `TASK_REACT` logs `task react 0xPED: to 0xTARGET at X Y Z reaction
  0xR p6 %.2f p7 %.2f p8 N` for a ped. `ADD_RELATIONSHIP_GROUP` writes the name hash back and returns true for a
  non-zero name (mock assumption), logging `relationship group added 0xNAME`; `REMOVE_RELATIONSHIP_GROUP` logs
  `relationship group removed 0xNAME` for a known group.
- Clock starts 12:00:00 and does not advance by itself. `ADD_TO_CLOCK_TIME` normalises and wraps at 24 h.
  `PAUSE_CLOCK` and `SET_TIME_SCALE` only store their value.
- Controls on group 0 only. A press is just pressed on its tick and held until its release time
  (`MS + HOLD`, or the press tick itself without `+HOLD`); it is just released on the first tick at or
  after that time. `IS_CONTROL_PRESSED` is true while held, `IS_CONTROL_RELEASED` while not held.
  `DISABLE_CONTROL_ACTION` does nothing (tests count its calls).

Scenario flags for `python -m gta6mod run` and `g6_luau_runner` (all `@MS` times in mock game time; an
event fires on the tick whose time equals `MS`, so use multiples of 16):
`--press CTL@MS[+HOLD]` (CTL is an `INPUT_*` name, hashed like `GET_HASH_KEY`, or a number: decimal or `0x` hex; HOLD is how long it stays held, in ms); `--damage N@MS` (0 ≤ N ≤ 2147483647, as for `--wanted`) lowers the player ped's health by N (not below 0) unless it is
invincible, and the same for the vehicle the ped is in; `--wanted N@MS` sets the wanted level to N (a crime:
the mock does not apply the max here); `--waypoint X,Y,Z@MS` sets the waypoint.

### Mock UI (offline menus)

The in-game menu layer (`gta6mod.h` "UI layer", `g6_ui_api`; Luau `@gta6/ui`, Python `gta6mod.ui`, C++
`gta6mod/ui.hpp`) has one offline recorder with the same rules and transcript in C (`runtime/src/mock_backend.c`,
used by `g6_luau_runner`, `plugin_check` and `trainer_mock_test`) and Python (`runtime/mock_ui.py`, the
`MockBackend`'s `ui`; `CAbiUi` drives the C one). `sdk/tests/python/test_ui.py` checks that both produce the same
transcript for the same frame function.

- One UI frame is drawn after every tick (`g6_luau_runner`, `scenario.drive`). It runs every registered frame
  function once; while the menu is hidden only the ones registered as *always* run. The frame is 1920x1080,
  `dt` 1/60 s.
- Each call is one transcript line, indented two spaces per open scope: `frame <name>`, `begin <title>`, `end`,
  `next_window_pos <x> <y>[ (first use)]`, `text <text>`, `button <label>[ (clicked)]`,
  `checkbox <label> = 0|1`, `slider_int <label> = <n>`, `slider_float <label> = <%.3f>`,
  `input_text <label> = <text>`, `combo <label> = <index> (<item>)`, `separator`, `same_line`,
  `tree_node <label>[ (open)]`, `tree_pop`, `tab_bar <id>`, `tab_item <label>[ (selected)]`, `end_tab_item`,
  `end_tab_bar`, `color_edit <label> = <r> <g> <b> <a>` (`%.3f`), `plot_lines <label> (<n> values[, <overlay>])`.
  Indices are 0-based in the transcript (Luau's `ui.combo` is 1-based). HUD drawing (`ui.draw`) writes one
  `draw ...` line per call (formats: sdk/docs/ui_draw.md, "Mock transcript"); a clip rect left pushed is an error.
- `--ui-click LABEL@MS` / `ui_click`: the next widget with exactly that label clicks (a button returns true once,
  a checkbox flips, a tree node opens or closes, a tab is selected, a closable window's close button).
  `--ui-set LABEL=VALUE@MS` / `ui_set`: checkbox `1`/`0`, slider number (clamped), input text, combo index or item
  text, color `r,g,b,a`. `--ui-menu 0|1@MS` / `ui_menu`: hide or show the menu. The interaction waits in a queue
  until such a widget is drawn; `--expect-clean` fails on interactions left in the queue.
- Tree nodes start closed; the first tab of a tab bar is selected; windows are always open.
- A frame function that leaves a window, tree node, tab bar or tab item open is an error (logged at ERROR, counted;
  `--expect-clean` fails). In-game the overlay repairs it with ImGui's error recovery and logs it.
- While a frame runs, natives are refused (`G6_E_NOT_ON_SCRIPT_THREAD`), as on the in-game render thread. Work that
  needs natives goes through `ui.defer(fn)`, which runs `fn` on the next tick.
- `--expect-ui TEXT` (runner) passes when some frame's transcript contains TEXT; `--print-ui` (runner and
  `python -m gta6mod run`) prints the last frame's transcript.
- The driver (event parsing, one frame per tick, the `--expect-clean` checks) is `runtime/src/mock_world.cpp`,
  shared by `g6_luau_runner` and `g6_python_test`. `--ui-log FILE` writes every frame's transcript run-length
  encoded by mock time (`@ 0-480 ms` then the transcript those consecutive frames share; a tick without a frame
  ends a run); `--expect-ui-log FILE` compares. `sdk/tests/ui/trainer_menu.ui.txt` and `ui_widgets.ui.txt` are the
  Luau runs of `trainer_menu` and `tests/scenarios/ui_widgets.luau`; the Python mock (`test_embedded_ui.py`) and
  the in-game Python host (`g6_python_test`) must reproduce them.
- In game, Python frame functions are recorded on the script thread once per tick and replayed by the runtime
  (docs/python_host.md, "Python UI"): an interaction reaches them on the next tick, and a tree node or tab that
  opens shows its contents one frame later. The rules above hold unchanged.

**trainer_menu** (Luau `examples/trainer_menu`, Python `examples/python/trainer_menu.py`, C++ plugin
`runtime/loader/plugins/g6trainer`): toggles without a key (`m.toggle(nil/None, ...)`), flipped from the menu
through `ui.defer`. God mode and Never wanted behave and log as `god_mode` and `never_wanted` below; `Heal` logs
`healed`. A script refreshes the shown position, health and wanted level every 100 ms (and clears a wanted level
while Never wanted is on, logging `cleared wanted level <n>`). Window `Trainer` (C++: `gta6mod trainer`) at
(40, 120) on first use: `checkbox God mode`, `checkbox Never wanted`, `button Heal`, `separator`,
`text Player: <x> <y> <z>` (`%.1f`), then health and wanted level.

### Behaviour and log lines

Logs use the mod name as the source (`[INFO] god_mode: god mode ON`). Floats use `%.1f` / `%.2f`.

- **god_mode**, key 47 toggle.
  On: `set_invincible(true)`, `set_can_ragdoll(false)`, `heal()`, remember the ped, log `god mode ON`.
  Every 250 ms while on: if `player.ped()` differs from the remembered ped, reapply invincible and
  ragdoll to the new ped, remember it and log `new player ped, god mode reapplied`; then if
  `health < max_health`, `heal()` and log `health topped up to <max>`.
  Off: `set_invincible(false)`, `set_can_ragdoll(true)` on the current ped, log `god mode OFF`.
- **never_wanted**, key 74 toggle.
  On: save `max_wanted()`, `set_max_wanted(0)`, `clear_wanted()`, log
  `never wanted ON (max wanted level was <saved>)`.
  Every 500 ms while on: if `wanted_level() > 0`, `clear_wanted()` and log `cleared wanted level <n>`.
  Off: `set_max_wanted(saved)`, log `never wanted OFF (max wanted level restored to <saved>)`.
- **waypoint_teleport**, key 73.
  No waypoint: warn `no waypoint set`. Otherwise `find_ground(x, y, 1500)`; on failure warn
  `no ground found at <x> <y>; not teleporting`; on success `teleport((x, y, z + 1))` (moves the vehicle
  when the player is in one) and log `teleported to <x> <y> <z+1>`.
- **vehicle_spawner**, key 52; model `enduro` (a tier-A GTA VI vehicle model, `findings/phase5/42_spawning.md` §7).
  Spawn at `ped.offset(0, 5, 0)` with the ped's heading; on failure warn `could not spawn enduro`; on
  success `put_into(veh)` and log `spawned enduro and seated the player`.
  Every 1000 ms: if the player is in a vehicle with `health < max_health`, repair it and log
  `repaired vehicle (<before> -> <after>)`.
- **objective_overlay**, action `INPUT_CONTEXT`. Press: `ui.objective("Reach the marker", 1000)`, log
  `objective set`. Every tick: if `objective_displayed()`, `draw.rect(0.5, 0.08, 0.32, 0.05, (0, 0, 0, 160))`;
  when the displayed state changes, log `objective displayed` / `objective gone`. Scenario `--press
  INPUT_CONTEXT@496`, 2000 ms: the mod logs `objective set`, `objective displayed`, `objective gone`; the mock logs
  `objective shown: Reach the marker (1000 ms)`, one `draw rect 0.500 0.080 0.320 0.050 heading 0.0 rgba 0 0 0 160
  p0 0` and `objective cleared`.
- **time_control**, actions `INPUT_MULTIPLAYER_INFO` and `INPUT_SPECIAL_ABILITY`. Time scales cycle 1.0 → 0.5 → 0.2 → 1.0.
  `INPUT_MULTIPLAYER_INFO` tapped (released at most 300 ms after the press): set the next scale, log
  `time scale <s %.2f>`. `INPUT_MULTIPLAYER_INFO` held 1000 ms, and on stop: if the scale is not 1.0, set 1.0
  and log `time scale reset to 1.00`. `INPUT_SPECIAL_ABILITY`: `clock.add(1, 0, 0)`, log `clock <HH>:<MM>`.

## Example mods (phase 1 deliverable)

Each mod exists in Python (`sdk/examples/python/<mod>.py`) and Luau (`sdk/luau/examples/<mod>/init.luau`),
with the same behaviour and the same log lines.

| Mod | Actions (GTA VI script keys; default pad button in brackets, [control_bindings.md](api/control_bindings.md)) | Shows |
|---|---|---|
| `god_mode` | `INPUT_DETONATE` (D-pad right) toggle | toggles, `every`, reapply when the player ped changes, clean disable |
| `never_wanted` | `INPUT_VEH_HEADLIGHT` (D-pad right) toggle | saving and restoring game state, periodic clearing |
| `waypoint_teleport` | `INPUT_VEH_DUCK` (hold X 200 ms in STANDARD_LAYOUT, hold B in the experimental layouts) teleport | waypoint read, collision request, ground probe with retry and timeout, teleport with vehicle |
| `vehicle_spawner` | `INPUT_CONTEXT_SECONDARY` (D-pad left) spawn | model streaming, offsets, seating the player, auto-repair loop |
| `objective_overlay` | `INPUT_CONTEXT` (D-pad right) show | `ui.objective` / `objective_displayed`, `draw.rect` every tick (all medium, unverified live) |
| `time_control` | `INPUT_MULTIPLAYER_INFO` (View) tap: cycle time scale, hold 1 s: reset it; `INPUT_SPECIAL_ABILITY` +1 hour (bound only by settings-option sets; GTA V's `SPECIAL_ABILITY_SECONDARY` does not exist in GTA VI) | tap and hold on one key, clock and time scale, restore on stop |

## Unknowns (kept visible, not guessed)

| Unknown | Where it shows | How to resolve |
|---|---|---|
| Live confirmation of the bindings. The action keys are confirmed statically (`findings/phase5/31_controls.md`; every example action is in the build's action table) and the default pad buttons are decoded from the game's control-scheme file ([control_bindings.md](api/control_bindings.md), G-096), but no press has been logged in game. There are no keyboard defaults in this build (PC keys reach the game as pad buttons). | every mod's `KEY_*` | Log `IS_CONTROL_JUST_PRESSED` for the example actions in game (G-080 live check in `gap.md`). |
| Model names and keys (G-131). A GTA VI model key is the 64-bit MurmurHash3 h1 of the lower-cased name (the archive name64), not joaat; `models.hash_of` / `models.hashOf` compute it and the model natives whose handler compares the full qword take it (code `m`, `re-db/.../script-vm.model_keys.json`). `vehicle_spawner` uses `enduro`, one of eight names whose key the `native` script library compares with `GET_ENTITY_MODEL` (`findings/phase5/42_spawning.md` §7). The story scripts pass no constant to the model natives (`findings/phase5/30_script_layer_evidence.md`). | `vehicle_spawner`, `models` | `IS_MODEL_VALID` / `IS_MODEL_IN_CDIMAGE` on `models.hash_of("enduro")` live, and `GET_ENTITY_MODEL` of a spawned enduro equal to that key. |
| `CREATE_VEHICLE` exists only as a GTA V seed hash (`unverified`). No handler of the 6,829 has its GTA VI shape (model, packed position, heading float, 16-byte handle return), and no call site passes it a constant model (`findings/phase5/30_script_layer_evidence.md`). | `Vehicle.spawn` | Trace the script runtime's spawn path (class methods, report 26) or a live call; until then `Vehicle.spawn` keeps the seed native, which real backends refuse. |
| Driver seat `-1` (`SEAT_DRIVER`) is statically confirmed: the `SET_PED_INTO_VEHICLE` handler maps seat `s >= -1` to internal seat `s + 1` (`-2` = any free seat), and scripts pass `-1` at 197 of the 203 sites that seat the player ped (`findings/phase5/30_script_layer_evidence.md`). | `Ped.put_into` | One logged seating in game. |
| Player id and the wanted-level argument: resolved statically. `player.id()` calls `GET_PLAYER_INDEX` (`0x144501320`), which returns 0 and feeds 3,113 direct 1-slot player arguments (`findings/phase5/30_script_layer_evidence.md`). `GET/CLEAR_PLAYER_WANTED_LEVEL` take the player **ped**: their handlers load both slots into one 16-byte handle for the ped resolver `0x14526e340`, and every resolved call site passes both slots of one 16-byte native result (G-090). re-db types them `Ped` (`script-vm.param_types.json`), and `player.wanted_level()` / `clear_wanted()` pass `player.ped()`. The same evidence retypes 29 more nativedb `Player` parameters as `Ped` (G-094; for example GET_WANTED_SCORE, IS_PLAYER_BEING_ARRESTED, SET_EVERYONE_IGNORE_PLAYER); `_0x522F74636DF10201` stays `Player` (no resolved call site). | `player.wanted_level`, `player.clear_wanted` | One logged wanted-level read and clear in game (stage-4 `wanted_clear`). |
| Health scale (`200` ped, `1000` vehicle in the mock). | mocks only | The helpers use `max_health`, not constants. |

## Gaps the layer does not paper over

- **In/out entity pointers** (resolved, G-084). The in/out code `X` exists for the eight natives whose handlers
  read and write the pointer (`native-signatures.md`), and `delete()` / `release()` use it.
- **Status gating.** Nearly everything is `observed`, which real backends refuse without
  `allow_unverified`. The helpers do not bypass that. A mod may opt in to the exact `observed` natives it calls
  (`Mod.allow_observed` / `m.allowObserved`, [race.md](race.md) "Status opt-in"); the global policy is unchanged.
- **Unload hook** (resolved, G-086): the stop event above. It is offline-tested only (mocks, `plugin_check`,
  the runtime self-test with fake plugins); no unload has run in game.
- **On-screen output is unverified.** The script text paths are the objective line (`ui.objective`, G-087/G-120)
  and the busy spinner (`ui.busy_spinner`, G-087), and the only draw natives are `_DRAW_RECT` / `_DRAW_SPRITE_WITH_UV` (medium); none has been seen on screen. Mod
  feedback still goes to `log` first.

## Phases

1. **This branch:** `gen_names.py`, the Python and Luau helper layers, mock world, scenario flags, the five
   examples, tests (Python unittest per mod, runner checks per Luau mod, stale-output test for names).
2. In/out pointer signature code and `delete()` / `release()` helpers (done, G-084).
3. Model names from the decompiled scripts. (Control actions: done, `gta6mod.controls` replaced `GTA5Control`; bindings still unknown.)
4. `Mod.stop()` driven by the runtime on unload (done, G-086); per-mod config files.
5. Docs: generate a names reference page (`gen_docs.py`) next to the raw native pages.
