# The game's UI apps (API 0.10)

API 0.10 adds `g6_host_api.ui_apps`: the game's own fwui apps (the phone, the shop menu, the map, the pause menu, ...),
read the way the game's code reads them, and launched or closed through the game's own functions. A mod can tell
**whether the phone is open and which screen it shows**, open the phone straight at one of its apps, and close it.

**Status: verified offline only.** The reads and calls are tested against a fake 1.0.2.1 image that holds the pinned
game code (`ui_apps_test`), against the mock registry from C, Python and Luau, and the runtime binds the layer against
the 1.0.2.1 file image in its self-test. **Nothing here has run in the game.** Launch and close ship **off**
(`[ui_apps] calls=0`) until the live checks at the end pass. Evidence for every offset and rule:
`findings/phone/20_ui_app_layer_evidence.md`; constants and pins: `sdk/runtime/loader/src/ui_apps_consts.hpp`.

**No overlays on the phone.** Mod phone apps are meant to live inside the game's own phone app, in its screens and data
bindings. Nothing in this layer draws, and no SDK feature draws over the phone. The road to native phone pages is
"Native phone pages" below.

## The model

The game keeps every fwui app (29 in `data/ui/loose/app_data`) in one registry keyed by joaat of the app id. The
**phone is one app**, `cellphone` (`0xC44A10D7`); its home screen and its apps (contacts, messenger, taxi, ...) are
flow states inside it. Per app the game answers three questions, and the SDK answers them the same way:

| question | game function | SDK answer |
|---|---|---|
| active? | `IsActive` `0x14006e5d0` | phase byte == 2. For `cellphone`: **the phone is open** (the game's own test, e.g. before posting a feed message) |
| running? | `IsRunning` `0x1400e87b0` | active, not blocked, and two app-flag bits allow it (meaning unknown; the phone has flags 0) |
| state | `GetState` `0x1406affb0` | the state on top of the app's flow stack; **the app's own id when nothing is pushed**; 0 when not registered |

The reads are guarded memory reads (no natives, no locks, no game code run), safe from any thread, and can be one
frame stale. Launch and close call the game's `0x141db5050` / `0x1423555d0` as its scripts do.

## What a mod gets

| Piece | C (`gta6mod.h`) | Python | Luau |
|---|---|---|---|
| the table | `g6_ui_apps_get(api)` (NULL before 0.10) | `ui.apps_available()` | `ui.appsAvailable()` |
| what is allowed now | `caps()` → `G6_UIAPPS_CAP_READ / LAUNCH / CLOSE` | `ui.app_caps()` | `ui.appCaps()` |
| all fields | `read(app, &info)` → `g6_ui_app_info` | `ui.app_info(app)` → `ui_apps.AppInfo` | `ui.appInfo(app)` → table |
| single answers | `is_active(app)`, `is_running(app)`, `state(app)` | `ui.app_is_active`, `ui.app_is_running`, `ui.app_state` | `ui.appIsActive`, `ui.appIsRunning`, `ui.appState` |
| registered ids | `list(out, cap)` | `ui.app_list()` | `ui.appList()` |
| launch | `launch(app, entry, &result)` | `ui.app_launch(app, entry=0)` → result (raises `UiAppsError`) | `ui.appLaunch(app, entry?)` → ok, status, result |
| close | `close(app, 0)` | `ui.app_close(app)` | `ui.appClose(app)` → ok, status |
| phone events | (poll `read`) | `gta6mod.phone`: `@phone.on_change`, `phone.Watcher`, `is_open()`, `screen()`, `screen_name()` | `@gta6/phone`: `phone.onChange(fn)`, `phone.watcher()`, `isOpen()`, `screen()`, `stateName(h)`, `stateLabel(h)`, `open(entry?)`, `close()` |
| constants | `G6_APP_CELLPHONE`, `G6_APP_SHOP_MENU`, `G6_PHONE_STATE_CAMERA`, `G6_UIWHY_*` | `ui.APP_CELLPHONE`, `ui.APP_SHOP_MENU`, `ui.PHONE_STATE_CAMERA`, `ui_apps.Why` | `phone.APP_CELLPHONE`, `phone.APP_SHOP_MENU`, `phone.PHONE_STATE_CAMERA`; `why` as a string |

In Python and Luau an app or a state can be given as a name (`"cellphone"`, `"to_app_contacts"`): it is hashed with
joaat. `ui_apps.state_name(h)` / `phone.stateName(h)` turn a hash back into a name from a list of the phone flow's
state and link names.

```python
from gta6mod import phone, ui
from gta6mod.game import Mod

m = Mod("phonelog")

@phone.on_change
def changed(ev):                       # ev.kind: "opened" | "screen" | "closed"
    m.log(f"{ev.kind}: {ui.app_state_name(ev.screen) or hex(ev.screen)}")

if ui.app_caps() & 2:                  # launch allowed (in game: mode=full and [ui_apps] calls=1)
    ui.app_launch(ui.APP_CELLPHONE, "to_app_contacts")
```

```lua
local phone = require("@gta6/phone")
local script = require("@gta6/script")
phone.onChange(function(ev) script.log("info", ev.kind .. " " .. phone.stateLabel(ev.screen)) end)
local ok, status, result = phone.open("to_app_taxi")
```

### `why`

| value | C | meaning |
|---|---|---|
| ok | `G6_UIWHY_OK` | answered |
| unbound | `G6_UIWHY_UNBOUND` | not build 1.0.2.1, or a pinned game function differs: every answer is 0 |
| no_registry | `G6_UIWHY_NO_REGISTRY` | the UI manager does not exist yet (early start) |
| not_registered | `G6_UIWHY_NOT_REGISTERED` | no app with that id (the game answers inactive / 0 too) |
| bad_registry | `G6_UIWHY_BAD_REGISTRY` | a registry value failed a plausibility check or a read |
| unknown_layout | `G6_UIWHY_UNKNOWN_LAYOUT` | the app is not of the generic kind; reading it would mean running a game virtual function, which the SDK does not do |
| bad_app | `G6_UIWHY_BAD_APP` | the app's controller or state stack could not be read |

## Launch and close

- **Where:** only from a plugin tick on the game script thread (Python and Luau: a script, not a UI frame function);
  elsewhere `G6_E_NOT_ON_SCRIPT_THREAD`. The game's own code queues a launch or close that comes from a thread other
  than the UI thread that owns the registry, so the call is safe either way; which case applies is live check A-4.
- **When allowed:** `[runtime] mode=full` and `[ui_apps] calls=1` in `gta6mod_runtime.ini`. Otherwise
  `G6_E_NOT_IMPLEMENTED` (logged up to five times with the reason). `caps()` says what is allowed now.
- **Entry point** (`entry`): the hash of a flow entry point of the app, 0 for its default. The game's own
  `rage__StateAppLauncher` passes its `EntryPoint` member in this slot. For the phone: `to_app_contacts`,
  `to_app_text_messenger`, `to_app_news`, `to_app_social_media`, `to_app_payment`, `to_app_fitness`, `to_app_gallery`,
  `to_app_payment_video`, `to_app_property_management`, `to_app_taxi`, `to_app_settings`, `to_app_dating`, `default`
  (calls, camera, crypto, weather, vehicle management have no direct entry).
- **Result** of a launch (the game's return): 0 launched, 3 the game did not find the app, 1 queued from a thread
  that does not own the registry (or the app's own answer 1); other values are the app's own and unknown.
- **Close** sends the game's close message with flag **0**, the form three of the game's four call sites use. The flag
  is a bool whose meaning is unknown; `flag != 0` returns `G6_E_NOT_IMPLEMENTED`.
- An app that is not registered gets `G6_E_NOT_FOUND` and nothing is sent. A fault inside the game's function is
  caught, logged, and turns launch/close off until restart (`G6_E_INTERNAL`); reads go on.

## State hashes

Only one phone state is confirmed by the game's own code: `phone_app_camera` (`0x4AA67983`), which `0x1423bf890`
compares with the cellphone app's state. While nothing is pushed the state is the app id itself
(`0xC44A10D7` for the phone). The names in `ui_apps.state_name` (phone flow states such as `contacts_main`,
`text_messenger_chat`, link keys such as `to_app_taxi`) are exact hashes of candidate names; which of them the phone
really reports for each screen is live check A-3. Treat any other value as opaque and compare it from tick to tick.

## Phone events

`gta6mod.phone` and `@gta6/phone` poll the phone app once per script tick:

- **opened**: it became active (also on the first poll if it is already open); `screen` is the state it opened on;
- **screen**: while open, the state changed (`previous` → `screen`);
- **closed**: it became inactive (or left the registry); `screen` is the last state seen while open.

A read whose `why` is not ok / not_registered keeps the last known state, so one bad frame does not flap
open/closed. An open-close shorter than one tick is not seen. `phone.Watcher` (Python) / `phone.watcher()` (Luau) is
the same logic for manual polling; its `feed(info)` is pure and drives the tests.

## Offline

The mock backends hold a fake registry with the real rules: `cellphone` and `shop_menu` registered, inactive, state =
the app id. A launch makes the app active and running with state = the entry point (or the app id); a close makes it
inactive. Mock calls log `ui_apps: launch 0x... entry 0x...` / `ui_apps: close 0x...` (INFO, source `mock-ui-apps`).

| control | C mock (`gta6mod_mock.dll`) | Python (`PyUiApps`, also on `CAbiBackend`) |
|---|---|---|
| set an app | `g6_mock_ui_app_set(app, active, running, state)` (registers when new; state 0 = the app id) | `backend.ui_apps.set_app(app, active, running=None, state=0)` |
| remove | `g6_mock_ui_app_remove(app)` | `remove_app(app)` |
| as `[ui_apps] calls=0` | `g6_mock_ui_apps_calls(0)` | `set_calls(False)` |
| reset | `g6_mock_ui_apps_reset()` | `reset()` |

Both mocks refuse launch/close inside a UI frame function (`G6_E_NOT_ON_SCRIPT_THREAD`), the rule the mocks apply to
natives. They do not check for a plugin tick (the Luau runner and the Python ctypes backend tick their scripts
outside `g6_mock_step`); the runtime does, so a call from a thread of the mod's own fails in game only. Scenario event, same in `python -m gta6mod run` and `g6_luau_runner`:

```
--phone open@MS | --phone close@MS | --phone SCREEN@MS      (SCREEN: a state name, hashed, or 0x hex; opens the phone)
```

The example `phone_log` (Python `sdk/examples/python/phone_log.py`, Luau `sdk/luau/examples/phone_log`) logs every
event; both print the same lines:

```
python -m gta6mod run sdk/examples/python/phone_log.py --ms 2500 --phone open@496 --phone contacts_main@1008 --phone phone_app_camera@1504 --phone close@2000
```

## Native phone pages (what comes next)

The goal is mod apps inside the phone: a page hosted by the phone's own flow, filled through its data bindings, with
its own entry point that `app_launch(cellphone, joaat("to_app_<mod>"))` opens. Already in place: row replacement of
existing `ui_content` slots (`docs/ui_content.md`), unused donor rows (`app_sandbox`), launch at an entry point and
open/screen detection (this layer). Missing, in order: the natives that create a data provider and bind its members
(the producers of `UiHomeScreenApp`, `UiContactsApp`, ... live in the script `gamemodes`), reading the `CELLPHONE`
event channel without taking messages the game needs, the `phone_launcher` row edit that hosts a new flow, and list
inserts for a home-screen tile, contacts and message threads. The recipes are in
`findings/phone/20_ui_app_layer_evidence.md` §6.

## Live checks (open)

Run in LarpCity with `mode=full` (A-1..A-3 need only the reads):

| id | check | expect |
|---|---|---|
| A-1 | `ui.app_list()` at the main menu and in play | 29 ids incl. `0xC44A10D7` |
| A-2 | open the phone with the pad; `ui.app_info("cellphone")` | active 1, running 1, why ok; after closing: active 0, state = the app id |
| A-3 | log the state per phone screen (home, contacts, messenger, camera) | camera = `0x4AA67983`; record the rest |
| A-4 | `[ui_apps] calls=1`, `ui.app_launch("cellphone")` from a tick | the phone opens; result 0 (run now) or 1 (queued) |
| A-5 | `ui.app_launch("cellphone", "to_app_taxi")` | the phone opens in taxi |
| A-6 | `ui.app_close("cellphone")` while open | the phone closes; nothing else changes |

Until A-4..A-6 pass, keep `[ui_apps] calls=0` for players. Gap: `gap.md` G-134.
