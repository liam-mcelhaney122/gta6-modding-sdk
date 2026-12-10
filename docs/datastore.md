# Mod values under ScriptDatastoreRoot (`gta6mod.datastore`, `@gta6/datastore`, `gta6mod/datastore.h`)

A mod publishes numbers and flags that the game's UI can bind, the way the shipped HUD binds the wanted level
(`ScriptDatastoreRoot.wantedInfo.wantedLevel`). **Nothing of this has run in game yet** (G-121). Offline it is tested
on the Python mock, the Luau mock world and the C mock world.

What it is for: a UI row you replace (`gta6mod.ui_content`, [ui_content.md](ui_content.md)) binds
`PATH_ABSOLUTE ScriptDatastoreRoot.<container>.<field>`, and your script writes the value. It carries **int, float and
bool only**: the game has no text, string or list adder in this native family. Text and lists for a mod screen need
the data-root route (findings/phase5/43 §4), which is not built.

## Use

| | Python | Luau | C |
|---|---|---|---|
| key | `datastore.key("speed")` | `datastore.key("speed")` | `g6_ds_key("speed")` |
| top-level container | `c = datastore.container("myModHud")` | `local c = datastore.container("myModHud")` | `g6_ds_container(api, 0, key, &id)` |
| nested container | `c.container("best")` | `c:container("best")` | `g6_ds_container(api, parent, key, &id)` |
| add a value | `c.add_int / add_float / add_bool(name, value)` | `c:addInt / addFloat / addBool(name, value)` | `g6_ds_add_int / _float / _bool(api, parent, key, v, &id)` |
| write | `entry.set(v)` | `entry:set(v)` | `g6_ds_write_int / _float / _bool(api, id, v)` |
| remove | `c.remove()`; top-level containers also at the mod's stop | `c:remove()`; also at the plugin's stop | `g6_ds_remove(api, id)` (you remove) |
| failure | `DatastoreError` | a Luau error | `G6_E_NOT_FOUND` (id 0), or the native call's status |

```python
from gta6mod import datastore, script

@script.register("race_hud")
def main():
    hud = datastore.container("pinkSlipsHud")     # ScriptDatastoreRoot.pinkSlipsHud
    lap = hud.add_int("lap", 1)
    time = hud.add_float("lapTime", 0.0)
    while True:
        time.set(current_lap_seconds())
        yield script.wait(100)
```

All calls are natives: from a script tick, never from a frame function. The natives are `observed`: in game the mod
needs `allow_unverified` or the per-mod opt-in (`Mod.allow_observed`, [race.md](race.md) "Status opt-in").

## Rules (evidence: findings/phase5/37 §G-121, 43 §3)

- **Keys are case-sensitive** joaat of one path segment, underscore and case as in the UI file
  (`key("wantedInfo")` = `0xF790A7D4`). The generic `Hash` arguments of the raw natives lower-case a string
  (GET_HASH_KEY), which is the wrong hash here; these helpers always pass the number.
- A top-level container is `_DATABINDING_ADD_DATA_CONTAINER_FROM_PATH_BY_HASH(path 0, key)`. Path 0 is the store's
  default parent; the game's own `scriptbase` adds `wantedInfo` exactly this way. The helpers do not build path
  objects (script `uint[]` arrays).
- Every add returns entry id 0 while the game's script datastore is not open (`[0x149e24980]` null). Who opens it is
  not established; the wanted HUD works in the shipped game, so it is presumably open once scripts run
  [assumption].
- Each add is made once per (parent, key): Python and Luau cache the entry and return it again; a key keeps its kind.
  What the game does on a second add of the same key is not read, so the helpers never make one.

## Not established (live checks in gap.md, G-121)

- That an edited row bound to `ScriptDatastoreRoot.<container>.<field>` shows the value, and whether it picks up a
  container added after the screen bound its path.
- Whether `_DATABINDING_REMOVE_DATA_ENTRY` on a container removes its children (the mocks assume it does).
- Whether entries outlive the script thread that added them (they belong to the root node, not to a thread,
  [assumption]).

## Mock behaviour

Python `MockWorld.datastore` (id -> `[parent, key, kind, value]`, `datastore_open`), the C++ mock world
(`g6mock::set_datastore_open`) and therefore the Luau runner log `datastore: add <kind> 0x<KEY> under <parent|root> =
id N (value)`, `datastore: id N = value` and `datastore: removed id N (k entries)`. A second add of an existing key
returns its id there: a mock assumption, not the game's behaviour.
