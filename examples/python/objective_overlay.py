"""Objective overlay: press E to show a mission objective line for a second, and draw a dark bar behind it for as
long as the game reports the objective as displayed.

Shows ``ui.objective`` / ``ui.objective_displayed`` (the _UILOG cached objective) and ``draw.rect`` (the script 2D
draw builder). Every native here is static evidence only (medium confidence, unverified live, G-087): whether
the text and the bar appear, and where, is what a live run has to show. The bar's position and size assume
GTA V's 0..1 screen units, which are not confirmed for GTA VI.

Offline run (mock world): E at 496; the objective is displayed from 496 until its 1000 ms run out at 1504.

    python -m gta6mod run sdk/examples/python/objective_overlay.py --ms 2000 --press INPUT_CONTEXT@496

Twin of sdk/luau/examples/objective_overlay. Behaviour and log lines: sdk/docs/script_layer.md.
"""
from gta6mod import ui
from gta6mod.game import Control, Mod, draw

# Config: GTA VI input action (sdk/docs/api/controls.md). Default pad buttons: sdk/docs/api/control_bindings.md (no keyboard defaults in this build).
KEY_SHOW = Control.CONTEXT  # D-pad right (PAD_LRIGHT) in all three layouts
TEXT = "Reach the marker"
SHOW_MS = 1000
BAR = (0.5, 0.08, 0.32, 0.05)  # centre x, centre y, width, height (GTA V screen units, unconfirmed in GTA VI)
BAR_COLOR = (0, 0, 0, 160)

m = Mod("objective_overlay")
state = {"shown": False}


@m.on_key(KEY_SHOW)
def show():
    ui.objective(TEXT, SHOW_MS)
    m.log("objective set")


@m.loop
def overlay():
    shown = ui.objective_displayed()
    if shown:
        draw.rect(*BAR, BAR_COLOR)  # a draw item lasts one frame: draw it every tick
    if shown != state["shown"]:
        state["shown"] = shown
        m.log("objective displayed" if shown else "objective gone")
