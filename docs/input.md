# Mod input: the host's pads and keys as mod actions

API 0.5 adds an input layer to the runtime (`g6_host_api.input`, read with `g6_input_get`). With it, a mod can
define its own controller and keyboard inputs. The first user is a manual gearbox (`examples/python/manual_shift_input.py`
and its Luau twin), which needs shift up, shift down and an optional clutch that is a button or an analog trigger.
The game itself has no gear, shift or clutch action.

**Status: verified offline only.** Every rule below is tested against the mocks (C mock DLL, pure-Python mock,
the Luau runner) and the runtime's offline self-test. Nothing has run in the game yet. The list of what
must be checked live is at the end.

## What a mod gets

| Piece | C (`gta6mod.h`) | Python (`gta6mod.game` / `gta6mod.input`) | Luau (`@gta6/game` / `@gta6/input`) |
|---|---|---|---|
| define an action | `action_register(desc)` | `a = m.action("shift_up", default=Pad.RB, key=Key["2"])` | `local a = m.action("shift_up", { default = Pad.RB, key = Key["2"] })` |
| analog action | `kind = G6_INPUT_ANALOG` | `analog=True` | `analog = true` |
| read it this tick | `action_state` | `a.pressed`, `a.just_pressed`, `a.just_released`, `a.value`, `a.held_ms`, `a.claimed` | `a:pressed()`, `a:justPressed()`, ... |
| react to it | (poll) | `@m.on_action(a, on="press" / "release" / "hold", ms=, repeat_ms=, max_ms=)` | `m.onAction(a, fn, { on = ..., ms = ..., repeatMs = ..., maxMs = ... })` |
| keep it from the game | `claim_set(a, 1)` | `m.claim(a, b, when=fn_or_toggle)` | `m.claim({ a, b }, { when = fn })` |
| menu open: other mods' input off (ABI 1.1) | `modal_set("menu", 1)`, `modal_held(NULL)` | `m.modal(True)`, `input.modal(owner, on)`, `input.modal_held()` | `m.modal(true)`, `input.setModal(owner, on)`, `input.modalHeld()` |
| the host stops mapping keys to its pad (ABI 1.2) | `host_keymap_set("kb", 1)`, `host_keymap_held(NULL)` | `m.host_keymap(True)`, `input.host_keymap(owner, on)`, `input.host_keymap_held()` | `m.hostKeymap(true)`, `input.setHostKeymap(owner, on)`, `input.hostKeymapHeld()` |
| add pad input | `inject_set(source, state)` | `m.inject(buttons=PadBit.A, rt=0.5)` | `m.inject({ buttons = PadBit.A, rt = 0.5 })` |
| raw state | `pad_state(slot)`, `key_down(vk)`, `frame_info` | `input.pad(slot)`, `input.key(vk)`, `input.frame()` | `input.pad(slot)`, `input.key(vk)`, `input.frame()` |
| rebinding | `action_rebind`, `config_save`, `config_load` | `a.rebind(text)`, `backend.input.save()` | `a:rebind(text)`, `input.save()` |
| what works here | `caps()` | `input.caps()` | `input.caps()` |

`m.action("x")` registers `"<mod name>.x"`. Registering the same name again (a reloaded mod) returns the same id. A
different kind is refused. `Mod.stop()` (and the host's stop event) releases the mod's claims, ends its injection and
unregisters its actions. When a C plugin unloads, the runtime unregisters its actions.

`on_action` handlers run in the mod's input script, on the tick the action fires, so `a.value` and `a.held_ms` read
that tick's frame. They must not wait in Luau. In Python, a generator handler runs as its own script, like a key
handler.

## Bindings

A bindings text holds one or more bindings separated by commas. One binding is one to four inputs joined by `+`:
the modifiers come first and the trigger comes last. Case and spaces do not matter, and the runtime stores the
canonical form (`"pad_rb , key_2"` becomes `"PAD_RB, KEY_2"`).

| Token | Meaning |
|---|---|
| `PAD_A` `PAD_B` `PAD_X` `PAD_Y` `PAD_LB` `PAD_RB` `PAD_LS` `PAD_RS` `PAD_START` `PAD_BACK` `PAD_UP` `PAD_DOWN` `PAD_LEFT` `PAD_RIGHT` | pad buttons |
| `PAD_LT` `PAD_RT` | triggers, 0..1. Pressed from 0.12 by default (about XInput's own trigger threshold, 30/255) |
| `PAD_LS_UP` `PAD_LS_DOWN` `PAD_LS_LEFT` `PAD_LS_RIGHT`, `PAD_RS_...` | half stick axes, 0..1. Pressed from 0.50 by default |
| `PAD_LT>0.30` | an axis with its own threshold (0 < t <= 1) |
| `PAD0_RB` .. `PAD3_RB` | one XInput slot. `PAD_` without a digit means any pad, including LarpCity's page pad |
| `KEY_A`..`KEY_Z`, `KEY_0`..`KEY_9`, `KEY_F1`..`KEY_F24`, `KEY_LSHIFT` `KEY_RSHIFT` `KEY_LCTRL` `KEY_RCTRL` `KEY_LALT` `KEY_RALT` `KEY_SPACE` `KEY_ENTER` `KEY_ESC` `KEY_TAB` `KEY_BACKSPACE` `KEY_UP` `KEY_DOWN` `KEY_LEFT` `KEY_RIGHT` `KEY_INSERT` `KEY_DELETE` `KEY_HOME` `KEY_END` `KEY_PGUP` `KEY_PGDN` `KEY_NUM0`..`KEY_NUM9` `KEY_NUMADD` `KEY_NUMSUB` `KEY_NUMMUL` `KEY_NUMDIV` `KEY_NUMDOT` `KEY_CAPSLOCK` `KEY_PAUSE` `KEY_COMMA` `KEY_PERIOD` `KEY_MINUS` `KEY_EQUALS` `KEY_SEMICOLON` `KEY_SLASH` `KEY_BACKSLASH` `KEY_GRAVE` `KEY_LBRACKET` `KEY_RBRACKET` `KEY_QUOTE` | keys (Windows virtual keys) |
| `KEY_0x45` | any virtual key from 0x08 to 0xFE. Mouse buttons are not keys |
| `none` or empty | unbound |

Python and Luau helpers build the tokens: `Pad.RB`, `Pad.slot(0).RB` (Python), `Key.PGUP`, `Key["2"]`,
`Pad.LB + Pad.A` or `chord(Pad.LB, Pad.A)`, and `Pad.LT.at(0.3)` or `threshold(Pad.LT, 0.3)`.

## The frame

- **One snapshot per script tick.** Before any plugin script runs, the runtime samples the host once. It reads each
  connected XInput slot once, then the LarpCity page if it is there, then the keys that some binding uses (or that
  `key_down` asked about). From that one snapshot it computes every action. Every plugin and every language sees the
  same frame for the whole tick. Queries are valid on the script thread only; elsewhere they return
  `G6_E_NOT_ON_SCRIPT_THREAD`, including from a UI frame callback.
- **Edges and held time.** `just_pressed` is true on the tick a press begins and `just_released` on the tick it ends.
  `held_ms` is game time since the press began. On the release tick it is the length of that press. Game time pauses
  with the game.
- **A binding counts from a press it saw.** A button that is already down when its action is registered, or when the
  input gate opens, does not press the action until it is released and pressed again.
- **Chords: the most specific wins.** If two bindings share a trigger, all of the larger one's modifiers are held,
  and its modifiers include all of the smaller one's, then the smaller one does not press. For example, with
  `LB+RB` held, a plain `RB` binding stays off. It stays off until its trigger is released, even if the modifier is
  released first. A modifier pressed after the trigger does not make a chord. These are the hotkey rules of
  `script_layer.md`, applied across every mod's actions.
- **Analog value.** An analog action's value is its axis value (0..1), even below the press threshold. A bound
  button or key gives 1.0. A chord's value counts only while the chord is active.
- **The input gate.** The input reads as released in three cases: while the game window is not the foreground
  window (`G6_INPUT_GATE_UNFOCUSED`), while the UI overlay's menu is shown and has the input (`..._MENU`, from
  `g6ui_menu_open`), and once the runtime is stopping (`..._STOPPED`). Every pressed action then reports
  `just_released` once. Pads stay `connected`, but they read as idle. Claims and injection are cleared while the
  gate is closed.

## The ini file (rebinding)

`gta6mod_input.ini` sits next to `gta6mod_runtime.dll`. The runtime reads it at start. Five seconds after a mod
registers an action that has no line yet, or after a rebind, the runtime writes the file again. A mod can also call
`config_save` or `config_load` itself.

```ini
[bindings]
; Shift up (default: PAD_RB, KEY_2)
mt.shift_up = PAD_RB, KEY_2
mt.clutch = PAD_LT, KEY_3

[claim_actions]
; empty by default, see "Claiming" (b)
```

- A line overrides the mod's defaults. Lines for actions of mods that are not loaded are kept.
- A bad line is skipped, and the log names the first bad line. Unknown sections are dropped when the file is written.
- The file is written sorted by name, with each action's default in a comment.

## Hosts and sources

The runtime now runs under LarpCity (`dexnom-larp`). It read the input code there:
`crates/larp-hle/src/modules/gameinput.rs` (`poll`, `fallback`, `with_keys`, `keys`, `menu_share`),
`gameinput/mouse.rs`, `vehicle.rs` and `larp-core/src/pad.rs`.

| Source | When | Notes |
|---|---|---|
| XInput | always (`[input] xinput=1`) | `xinput1_4.dll`, else `xinput9_1_0.dll`, else `xinput1_3.dll`, loaded dynamically. The script thread asks only the slots that hold a pad. A watcher thread asks the empty slots once a second, because an empty slot can take tens of ms to answer (LarpCity measured about 67 ms) and must not stall a frame. Reading XInput beside LarpCity is harmless. |
| LarpCity page v2 | `[input] page=auto` and the page is mapped with the extension | LarpCity maps the page only with `LARP_TRAINER=1`. Its contents are the host pads' buttons ORed over the slots, host pad 0's raw axes (no keys merged; all 0 when slot 0 is empty), and LarpCity's key set. The axes and the keys read 0 while LarpCity is unfocused or while its F10 overlay or pipeline prewarm owns the input. `published_seq` is a seqlock over the axes, the source and the keys: the runtime reads it, the fields, then it again, retries a read that moved or was odd up to four times, and otherwise keeps its last snapshot for that tick. The buttons word (0x08) is outside the lock and keeps being published while LarpCity's overlay owns the input. This is the only way to see SDL pads and PlayStation HID pads (DualSense, DualShock 4), which XInput does not see. Page buttons count for `PAD_` (any pad) only; `PADn_` reads XInput. |
| keys | without the page, while this process owns the foreground window | `GetAsyncKeyState`, only for the keys that some binding uses. With the page, keys come from its `keys_down` instead. |

Without the page, a DualSense or an SDL pad is invisible to the runtime. LarpCity's own HID or SDL reader does not
publish its readings anywhere else.

LarpCity turns keys into a stand-in Xbox pad through `controls.ini` (`fallback` / `mnk_pad`) and merges it into
every pad (`with_keys`). Some key-made pad input is therefore never on the page's pad fields: mouse buttons as
shoulders or triggers, and `keyboard_driving`, which makes W and S the triggers at the wheel. A `PAD_` binding sees
real pads only, and a `KEY_` binding sees the key.

## Claiming

`claim_set(action, 1)`, or `m.claim(...)` while `when` holds, asks that the action's bound inputs not reach the game.
The runtime combines every mod's claims once per tick, after the plugin scripts ran, and it is the only mod-side
writer of the page.

**(a) Filtering the title's input from inside the process: not done.** Under VIctory this was possible for part of
the input, by hooking `xinput1_4!XInputGetState` and `user32!GetAsyncKeyState` in the host exe's import table.
Both were plain IAT imports of `victory.exe` at that build. That is not robust under LarpCity. LarpCity reads pads
through SDL3 (a DLL it loads itself) or its own PlayStation HID reader (hidapi `ReadFile`), and mouse buttons
through raw input. It also builds the title's pad from keys in its own code, so an import hook would miss most of
the paths. Patching LarpCity's reading objects in memory would mean changing the emulator at run time. The proper
place is LarpCity itself, which led to (c).

**(b) Fallback: `DISABLE_CONTROL_ACTION`.** The `[claim_actions]` section maps a physical input to game actions,
for example `PAD_RB = INPUT_VEH_SOMETHING, 0x1234ABCD`. While an input is claimed, those actions are disabled every
tick on control group 0. **The list is empty by default and stays empty until G-096 maps the game's default
buttons. So today this fallback does nothing, and a claim does not stop the game from seeing the input.** Two more
limits: the disable runs after the plugin scripts, and whether the game has already read its input by then is not
known (that ordering is GTA V behaviour, not verified on GTA VI). `caps()` reports `G6_INPUT_CAP_CLAIM_DISABLE`
only when the map is not empty.

**(c) LarpCity's shared input page v2 (implemented on the mod side).** The layout is fixed in
`docs/larp_input_page_v2.md`, and LarpCity's side is being written separately. The runtime does the following:

- It checks the page before any use. It runs `VirtualQuery` on `0x5A524F580000` (committed, read-write, 4 KiB),
  then checks the magic `ZROX`, then `ext_magic` `G6CL` and `ext_version >= 1`. It probes again every second
  until the page appears. Without the page, `caps()` reports neither `G6_INPUT_CAP_CLAIM_PAGE` nor
  `G6_INPUT_CAP_INJECT` ("claiming unavailable"), and the runtime writes nothing.
- It writes only the fields marked "mod": `claim_buttons` (GameInput bits, mapped from XInput's explicitly),
  `claim_flags` (bit 0 holds LT at 0, bit 1 holds RT at 0), `claim_keys` (VK 0x08 and up; mouse buttons cannot be
  claimed), and `claim_heartbeat`. It bumps the heartbeat every tick while anything is claimed. With no claim it
  writes zeros once and stops the heartbeat, and LarpCity lets the claims lapse within 1 s.
- An input that is still down when its claim ends stays claimed until it is released, so the game never sees a
  fresh press. This also applies to the (b) fallback.
- It clears everything on focus loss, while the overlay menu has the input, and when the runtime stops.
- Half stick axes cannot be claimed: the page has no field for them.
- Spec rule 4a: a button claim acts on host pads only. The keyboard stand-in pad's buttons come from keys, so
  claiming RB does not stop LarpCity's key bound to RB (E in Classic PC). A mod that wants that key kept from the
  game claims it too, as a `KEY_` binding of a claimed action or of its own claimed action. **The runtime does not
  yet read `controls.ini` to claim stand-in keys for claimed buttons.**
- Z-ROX page v1 alone (`menu_open` plus the menu heartbeat) holds D-pad, A, B, LB and RB all together. That could
  serve as a stopgap for paddles, but it is too coarse to use while driving. The runtime does not use it.

## Injection

`inject_set(source, state)`, or `m.inject(...)`, adds pad input that the game sees. One state holds buttons
(`G6_PAD_*`), lt and rt (0..1), and the sticks (-1..1). It lasts for the tick it was set in and the next one, so a mod
renews it every tick. NULL (or `None`, `nil`) ends it at once. The runtime combines every source: it ORs the
buttons, and for each axis it takes the value of largest magnitude. It writes the page's inject block once per tick
while anything is injected: `inject_seq` odd while writing, then even, then the fields, with `inject_slot = 0`. On
the first tick without an injection it writes an empty block once. Injection is cleared when the gate closes.
LarpCity merges the block like its keyboard stand-in pad and drops it 200 ms after `inject_seq` stops moving.
LarpCity does not latch injected presses as it latches keyboard taps, so a mod holds each press for at least one
title frame (one `m.inject` call already lasts two script ticks). With slot 0 empty, the injected pad arrives
through the keyboard stand-in's device. If another slot has a pad then, injecting brings the stand-in up as an
extra pad, carrying the keyboard too, until the block lapses. LarpCity ignores the block while its overlay or the
prewarm owns the input.
Without the page, `inject_set` returns `G6_E_NOT_IMPLEMENTED`. The API is general on purpose: a later keyboard mod
will rebuild LarpCity's keyboard support on it.

## Modal (input ABI 1.1)

A menu that is not the UI overlay (the g6modmenu Mods menu, a `gta6mod.menu` menu) takes the **input modal** while it
is open, so the buttons it navigates with do not also shift gears, fire hotkeys or reach other mods' claims.

```c
const g6_input_api* in = g6_input_get(host_api);
if (g6_input_has_modal(in)) in->modal_set("modmenu", 1);   /* on open  */
...
if (g6_input_has_modal(in)) in->modal_set("modmenu", 0);   /* on close */
```

- **Owner** = an action namespace (`[a-z0-9_.-]{1,63}`): the actions named `owner` or `owner.<anything>` belong to it,
  and injections whose `source` does. This is how actions are already named per mod (`Mod("modmenu")` registers
  `modmenu.up`, ...), so it works the same for C plugins, Python and Luau mods. Take the modal with the prefix of your
  own actions.
- While **any** owner holds it (from the next input frame on):
  - every action of no holder reads released: `just_released` once, then idle, value 0; a press still held when the
    modal ends needs a new press (as under the overlay gate);
  - those actions' claims are suspended (an input still down stays held back until it is let go, so the game never
    sees a fresh press), and their injections are kept but not sent;
  - the holders' own actions, claims and injections work as before (with two holders, both namespaces stay live);
  - `frame_info().gate` has `G6_INPUT_GATE_MODAL` (8). Raw reads (`pad_state`, `key_down`) are not gated: they have no
    owner. A mod that reads raw input checks that bit.
- `modal_set(owner, 1)` again changes nothing; `modal_set(owner, 0)` when not held changes nothing. At most
  `G6_INPUT_MAX_MODALS` (8) owners; more is `G6_E_INTERNAL`. Any thread.
- The runtime drops a plugin's modals when it unloads, and every modal at runtime stop. Python `Mod.stop()` and Luau
  `m.stop()` give back `m.modal(True)`.
- `modal_held(NULL)` = how many owners hold it; `modal_held(owner)` = 1 / 0.
- Compatibility: the two entry points are appended to `g6_input_api` (ABI 1.1). `g6_input_get` accepts a 1.0 table
  (`G6_INPUT_API_SIZE_1_0`); check `g6_input_has_modal(in)` before calling them. Python `has_modal`, Luau
  `input.hasModal()`.

## Host keymap (input ABI 1.2)

A mod that turns keys into pad input itself (the keyboard mod, `examples/keyboard`) must stop LarpCity from doing the
same, or every key would press twice. It holds the **host keymap**:

```c
const g6_input_api* in = g6_input_get(host_api);
if (g6_input_has_host_keymap(in) && (in->caps() & G6_INPUT_CAP_HOST_KEYMAP)) in->host_keymap_set("keyboard", 1);
```

- While any owner holds it, the runtime sets `HOST_KEYMAP_OFF` (bit 2 of `claim_flags`) on the page and keeps the
  claim heartbeat running even with no claim. LarpCity (page extension 2, `docs/larp_input_page_v2.md`) then builds
  its keyboard stand-in pad without keys. The mouse, LarpCity's hotkeys, its overlay and the title's keyboard
  device are not affected. A runtime that stops ticking lets the bit lapse within 1 s: LarpCity maps keys again.
- It is not an action claim: another owner's **modal does not suspend it**, and it stays while the **overlay menu**
  has the input (the title then gets no keyboard pad while a menu is open). It is **not written** while the window is
  unfocused or the runtime stops.
- `caps()`: `G6_INPUT_CAP_HOST_KEYMAP` (8) when the page is extension 2. The call works without it (the hold is
  recorded, nothing is written): check the bit before injecting keys.
- Owners are names like the modal's (`[a-z0-9_.-]{1,63}`), at most `G6_INPUT_MAX_KEYMAP_HOLDS` (8). A plugin's holds
  end when it unloads, all at runtime stop; Python `Mod.stop()` and Luau `m.stop()` give back `m.host_keymap(True)`.
- Compatibility: the two entry points are appended to `g6_input_api` (ABI 1.2, `G6_INPUT_API_SIZE_1_1` is the 1.1
  size). Check `g6_input_has_host_keymap(in)`; Python `has_host_keymap`, Luau `input.hasHostKeymap()`.

## Key taps (page extension 2)

LarpCity polls the keyboard every 8 ms; the runtime samples once per script tick (a game frame). A key pressed and
released between two samples used to be lost. With page extension 2, LarpCity also sets each key it saw go down in
`keys_pressed` (0x100), and the runtime takes that set at every snapshot and counts those keys as down for that one
frame. So a tap reads as one frame down (`just_pressed` then `just_released`) in actions and in `key_down`.
`caps()` reports `G6_INPUT_CAP_KEY_TAPS` (16). A tap while the input is gated is dropped, not replayed. Without the
page (keys from `GetAsyncKeyState`) a tap shorter than a tick is still lost.

## Default bindings of the manual gearbox

The defaults are the mod's choice, not game facts. The game's own default button for each of its actions is unknown
(G-096).

| Action | Pad | Key | Why |
|---|---|---|---|
| `mt.shift_up` | RB | `2` | paddle on the right bumper (Forza Horizon style) |
| `mt.shift_down` | LB | `1` | |
| `mt.clutch` (analog) | A | `3` | a button by default; `mt.clutch = PAD_LT, KEY_3` in the ini makes it an analog trigger |

The keys avoid every key that LarpCity's Classic PC profile binds (`CLASSIC_PRESET` in
`gameinput/mouse.rs` at `1addaee`). Those are W A S D G, Space, B, Shift, Ctrl, F, E, Tab, Q, C, CapsLock, Enter,
Backspace, V, M, Esc, P, T, the arrows, Z, X, Alt, H, R, I, J, K, L, numpad 0 and 4 to 9, numpad + and -, and mouse
buttons 3 to 5. Q is radio and E is interact at the wheel. Also avoided: LarpCity's own F9 and F10, the diagnostics
keys F7 and F8, the pad-mode stand-in keys (Esc, Tab, Enter, Backspace, X, Y, the arrows, Q, E, F, H), and our
overlay's Insert.

**Correction (2026-12-09):** the digits 1 to 4 are not free: LarpCity's `build_bindings` always maps them to the
D-pad (1 up, 2 down, 3 left, 4 right), in every profile. The title also gets LarpCity's keyboard device; whether the
title binds them itself is unknown. (The manual transmission mod now defaults to E / Q / LSHIFT, so this no longer
touches it.) To check a profile for clashes, compare the ini's `KEY_` tokens with the `controls.ini`
in `Larp\`. A Custom profile can bind anything. While the gearbox is claimed (in a vehicle, with the page), its keys
and buttons are held back from the game, so a clash matters only on foot. The pad defaults do clash at the wheel:
RB, LB and A are game buttons, and in Classic PC `keyboard_driving` also presses RB and LB from the mouse buttons.
That is why the example claims all three while the player is in a vehicle.

## Offline

The mocks implement everything above with the same engine. The C mock DLL and the runtime share
`runtime/src/g6_input_engine.h`. The pure-Python mock uses its line-for-line twin `python/gta6mod/input_engine.py`,
and `tests/python/test_input.py` runs one scenario through both and compares every tick and the page words.

| Flag (`g6_luau_runner`, `python -m gta6mod run`) | Effect |
|---|---|
| `--press PAD_RB@MS[+HOLD]`, `--press KEY_2@MS[+HOLD]`, `--press PAD_LT@MS` | a pad button, key or trigger (fully in), held like a control (`INPUT_*` names stay game controls) |
| `--axis PAD_LT=FROM:TO@MS[+RAMP]`, `--axis PAD_LS_UP=0.7@MS` | ramp a trigger or half stick axis over RAMP ms, or set it |
| `--focus 0\|1@MS` | the game window loses or regains the foreground |
| `--input-menu 0\|1@MS` | the overlay menu takes or gives back the input (separate from `--ui-menu`, which only shows mock frames) |
| `--larp-page 0\|1\|2@MS` | the simulated LarpCity page (claims and injection) goes away or appears; `2`: with extension 2 (host keymap, key taps) |
| `--input-ini FILE` (Python) | the ini file of the mock input layer |
| `--expect-log-count TEXT N` (runner) | exactly N log lines contain TEXT |

Mock pad slot 0 is always connected and idle; the other slots connect once a press uses them. The mock page is
memory in the mock DLL (`g6_mock_input_page_ptr`) or a `PageSim` in Python. It holds what the runtime writes; it does
not simulate LarpCity reading it. `g6_mock_input_page_version(2)` (Python `backend.page_version(2)`) makes it
extension 2, and `g6_mock_input_page_tap(vk)` (`backend.page_tap(vk)`) does what LarpCity's poll does for a tap.

## Checks still open (live)

1. LarpCity side of page v2: the claims and the inject block take effect in the title (paddles held back while
   driving, an injected button seen by the title), the heartbeat lapses and the 200 ms inject lapse.
2. The page's pads and keys: a DualSense (HID) and an SDL pad drive `PAD_` bindings, and `keys_down` matches.
3. Focus and overlay gate: alt-tab and the Insert menu release held actions; `g6ui_menu_open` follows the menu.
   LarpCity's own F10 overlay is not a gate here: the page has no field for it, and its buttons word and XInput
   keep reporting pads while it is open (its axes and keys read 0).
4. XInput loads under LarpCity, the empty-slot watcher finds a pad plugged in later, and no frame stalls.
5. The input snapshot runs once per script tick on the bound script thread (the tick hook itself is still unverified
   live, see the runtime README).
6. `gta6mod_input.ini` is written beside the runtime and a rebind survives a restart.
7. (b) stays inert until G-096. Once it maps buttons: whether `DISABLE_CONTROL_ACTION` after the plugin scripts
   still affects that frame.
8. Page extension 2 (LarpCity `merge/keyboard-mod`): with the host keymap held, LarpCity's keys stop pressing the
   stand-in pad while the mouse still looks and fires; the bit lapses 1 s after the runtime stops; a key tapped
   faster than a frame reaches an action once.
