"""Manual shift input: the input side of a manual gearbox (Forza Horizon style). Shift up, shift down and a clutch
that is a button or an analog trigger, as mod actions; while the player is in a vehicle the three are claimed, so
the paddles do not also reach the game (needs LarpCity's input page). It only logs gears: it does not drive.

Default bindings are this mod's choice, not game facts (sdk/docs/input.md, "Default bindings"): shift up RB / 2,
shift down LB / 1, clutch A / 3. Keys 1, 2 and 3 are not bound by LarpCity's Classic PC controls.ini profile.
gta6mod_input.ini rebinds them, e.g. ``mt.clutch = PAD_LT, KEY_3`` for an analog clutch on the left trigger.

Offline run (mock world): RB at 496 (N -> 1), 2 at 1008 (1 -> 2), LB at 1504 (2 -> 1), 1 at 2000 (1 -> N), A held
from 2496 for 300 ms (clutch in, out after 304 ms), the window in the background from 3008 to 3200 (RB at 3104 is
ignored).

    python -m gta6mod run sdk/examples/python/manual_shift_input.py --ms 3500 --press PAD_RB@496 --press KEY_2@1008 --press PAD_LB@1504 --press KEY_1@2000 --press PAD_A@2496+300 --focus 0@3008 --press PAD_RB@3104 --focus 1@3200

Twin of sdk/luau/examples/manual_shift_input (same log lines).
"""
from gta6mod.game import Key, Mod, Pad, player
from gta6mod.input import CAP_CLAIM_PAGE
from gta6mod.runtime import current

m = Mod("mt")
shift_up = m.action("shift_up", default=Pad.RB, key=Key["2"], label="Shift up")
shift_down = m.action("shift_down", default=Pad.LB, key=Key["1"], label="Shift down")
clutch = m.action("clutch", default=Pad.A, key=Key["3"], analog=True, label="Clutch (button or trigger)")

GEARS = ("R", "N", "1", "2", "3", "4", "5", "6")
state = {"gear": 1}  # N


def in_vehicle() -> bool:
    return player.ped().in_vehicle()


# While driving, the paddles and the clutch do not reach the game (needs LarpCity's input page).
m.claim(shift_up, shift_down, clutch, when=in_vehicle)

if current().backend.input.caps() & CAP_CLAIM_PAGE:
    m.log("input: claiming available")
else:
    m.log("input: claiming unavailable (no LarpCity input page)")


@m.on_action(shift_up)
def gear_up():
    g = state["gear"]
    if g < len(GEARS) - 1:
        state["gear"] = g + 1
        m.log(f"gear up: {GEARS[g]} -> {GEARS[g + 1]}")
    else:
        m.log(f"gear up: already in {GEARS[g]}")


@m.on_action(shift_down)
def gear_down():
    g = state["gear"]
    if g > 0:
        state["gear"] = g - 1
        m.log(f"gear down: {GEARS[g]} -> {GEARS[g - 1]}")
    else:
        m.log(f"gear down: already in {GEARS[g]}")


@m.on_action(clutch)
def clutch_in():
    m.log(f"clutch in ({clutch.value:.2f})")


@m.on_action(clutch, on="release")
def clutch_out():
    m.log(f"clutch out after {clutch.held_ms} ms")
