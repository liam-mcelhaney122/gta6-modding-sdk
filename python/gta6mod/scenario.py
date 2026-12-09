"""Offline scenarios: timed mock-world events for ``python -m gta6mod run`` and tests.

Event specs match ``g6_luau_runner`` (sdk/docs/script_layer.md, "Mock world"):

    press   CTL@MS[+HOLD] action CTL pressed on control group 0 at MS and held HOLD ms (default: that tick
                          only), then just released on the first tick at or after MS+HOLD; CTL is an INPUT_*
                          name (hashed with joaat) or a number (decimal or 0x hex script key)
    damage  N@MS          hurt the player ped (and its vehicle) by N unless invincible
    wanted  N@MS          set the wanted level to N (a crime; the max is not applied)
    waypoint X,Y,Z@MS     set the map waypoint
    ui_click LABEL@MS     the next widget labelled LABEL in the UI frame at MS is clicked (mock UI)
    ui_set   LABEL=V@MS   the next widget labelled LABEL takes value V (checkbox 1/0, slider, text, combo, r,g,b,a)
    ui_menu  0|1@MS       hide/show the menu (hidden: only frames registered with always=True run)

Host input (gta6mod.input, sdk/docs/input.md "Offline"; the rules of runtime/src/mock_world.cpp):

    press    PAD_RB@MS[+HOLD] / KEY_2@MS[+HOLD] / PAD_LT@MS   a host pad button, key or trigger (fully in), held
                          as a control is
    axis     PAD_LT=FROM:TO@MS[+RAMP]   ramp a trigger or half stick axis over RAMP ms (=V@MS: set it now)
    focus    0|1@MS       the game window loses / regains the foreground (input gated while lost)
    input_menu 0|1@MS     the overlay menu takes / gives back the input (gated while it has it)
    larp_page 0|1|2@MS    the simulated LarpCity input page (claims and injection) goes away / appears; 2 = with
                          extension 2 (host keymap, key taps)

Vehicle (gta6mod.vehicle, sdk/docs/vehicle.md "Mock car"):

    vehicle  driver|passenger|pilot|exit@MS   the player takes that seat in the scenario's car (pilot: a helicopter)
                          or gets out
    pause    0|1@MS       the game's pause (out of play, the car's physics stopped, target lapses go on)
    pedal    V@MS         the player's drive input -1..1 from MS on

Phone (gta6mod.ui_apps / gta6mod.phone, sdk/docs/ui_apps.md "Offline"; the mock registry's app "cellphone"):

    phone    open|close|SCREEN@MS   open the phone (state = its own id), close it, or show SCREEN (a state name,
                          hashed with joaat, or a 0x hex hash; opens the phone if it is closed)

``drive`` draws one UI frame after every tick when the backend has a UI that draws on request (the mock UIs).

An event fires on the tick whose time equals MS, so use multiples of the frame time (16 ms).
"""
from __future__ import annotations

from dataclasses import dataclass

from .joaat import joaat
from .types import Vector3

KINDS = ("press", "damage", "wanted", "waypoint", "ui_click", "ui_set", "ui_menu", "axis", "focus", "input_menu",
         "larp_page", "vehicle", "pause", "pedal", "phone")
INPUT_KINDS = ("axis", "focus", "input_menu", "larp_page")


def is_input_token(value: str) -> bool:
    """A host input (PAD_RB, PAD0_LT, KEY_2) rather than a game control (INPUT_*, a number)."""
    return value.upper().startswith(("PAD", "KEY_"))


@dataclass(frozen=True)
class Event:
    at: int
    kind: str
    value: object
    hold: int = 0  # press: ms the action stays held


def parse(kind: str, spec: str) -> Event:
    if kind not in KINDS:
        raise ValueError(f"unknown event kind {kind!r}")
    if kind.startswith("ui_"):
        value, sep, at = spec.rpartition("@")
        if not sep or not value:
            raise ValueError(f"{kind} needs LABEL@MS: {spec!r}")
        if kind == "ui_set":
            label, eq, v = value.partition("=")
            if not eq or not label:
                raise ValueError(f"ui_set needs LABEL=VALUE@MS: {spec!r}")
            return Event(int(at), kind, (label, v))
        if kind == "ui_menu" and value not in ("0", "1"):
            raise ValueError(f"ui_menu needs 0@MS or 1@MS: {spec!r}")
        return Event(int(at), kind, value)
    if kind == "vehicle":
        value, sep, at = spec.partition("@")
        if not sep or value not in ("driver", "passenger", "pilot", "exit"):
            raise ValueError(f"vehicle needs driver|passenger|pilot|exit@MS: {spec!r}")
        return Event(int(at), kind, value)
    if kind == "phone":
        value, sep, at = spec.rpartition("@")
        if not sep or not value:
            raise ValueError(f"phone needs open|close|SCREEN@MS: {spec!r}")
        if value in ("open", "close"):
            return Event(int(at), kind, value)
        return Event(int(at), kind, int(value, 16) if value.lower().startswith("0x") else joaat(value))
    if kind == "pedal":
        value, sep, at = spec.partition("@")
        v = float(value) if sep else float("nan")
        if not sep or not (-1.0 <= v <= 1.0):
            raise ValueError(f"pedal needs V@MS with -1 <= V <= 1: {spec!r}")
        return Event(int(at), kind, v)
    if kind == "larp_page" and spec.partition("@")[0] == "2":
        return Event(int(spec.partition("@")[2]), kind, 2)
    if kind in ("focus", "input_menu", "larp_page", "pause"):
        value, sep, at = spec.partition("@")
        if not sep or value not in ("0", "1"):
            raise ValueError(f"{kind} needs 0@MS or 1@MS: {spec!r}")
        return Event(int(at), kind, value == "1")
    if kind == "axis":
        from .input_engine import IN_AXIS, parse_input
        head, sep, at = spec.partition("@")
        token, eq, vals = head.partition("=")
        at, plus, ramp = at.partition("+")
        i = parse_input(token)
        if not sep or not eq or i is None or i.type != IN_AXIS:
            raise ValueError(f"axis needs PAD_LT=V@MS or PAD_LT=FROM:TO@MS+RAMP: {spec!r}")
        a, colon, b = vals.partition(":")
        start = float(a)
        end = float(b) if colon else start
        return Event(int(at), kind, (token, start, end), int(ramp) if plus else 0)
    value, _, at = spec.partition("@")
    at, plus, hold = at.partition("+")
    if plus and kind != "press":
        raise ValueError(f"only press takes +HOLD: {spec!r}")
    if kind == "waypoint":
        parts = [float(p) for p in value.split(",")]
        if len(parts) != 3:
            raise ValueError(f"waypoint needs X,Y,Z: {spec!r}")
        v: object = Vector3(*parts)
    elif kind == "press" and is_input_token(value):
        from .input_engine import parse_input
        if parse_input(value) is None:
            raise ValueError(f"unknown input {value!r}: {spec!r}")
        v = value
    elif kind == "press":
        v = joaat(value) if value[:1].isalpha() else int(value, 0)
    else:
        v = int(value)
        if kind in ("damage", "wanted") and not 0 <= v <= 0x7FFFFFFF:
            raise ValueError(f"{kind} needs 0 <= N <= 2147483647: {spec!r}")  # same rule as g6_luau_runner
    hold_ms = int(hold) if plus else 0
    if hold_ms < 0:
        raise ValueError(f"press needs HOLD >= 0: {spec!r}")
    return Event(int(at or 0), kind, v, hold_ms)


def apply(backend, ev: Event) -> None:
    if ev.kind == "press" and isinstance(ev.value, str):
        backend.press_input(ev.value, ev.hold)
    elif ev.kind == "press":
        backend.press_control(0, ev.value, ev.hold)
    elif ev.kind == "axis":
        token, start, end = ev.value
        backend.set_axis(token, start, end, ev.hold)
    elif ev.kind in ("focus", "input_menu", "larp_page"):
        backend.input_event(ev.kind, bool(ev.value))
        if ev.kind == "larp_page" and ev.value == 2:
            backend.page_version(2)
    elif ev.kind == "vehicle":
        backend.vehicle_event(ev.value)
    elif ev.kind == "pause":
        backend.pause_event(ev.value)
    elif ev.kind == "pedal":
        backend.set_pedal(ev.value)
    elif ev.kind == "phone":
        backend.phone_event(ev.value)
    elif ev.kind == "damage":
        backend.damage_player(ev.value)
    elif ev.kind == "wanted":
        backend.set_wanted(ev.value)
    elif ev.kind == "waypoint":
        backend.set_waypoint(ev.value)
    elif ev.kind == "ui_click":
        backend.ui.click(ev.value)
    elif ev.kind == "ui_set":
        backend.ui.set(*ev.value)
    elif ev.kind == "ui_menu":
        backend.ui.set_menu_open(ev.value == "1")


def drive(sched, backend, ms: int, events: list[Event] = (), frame_ms: int = 16, after_tick=None) -> int:
    """Tick ``sched`` for ``ms`` of mock time, firing ``events``. Returns the elapsed time. ``after_tick(t)`` runs
    after each tick's scripts and before ``backend.step`` (where ``backend.draw.transcript`` holds that tick's
    drawing; the step starts the next draw frame)."""
    draw = getattr(getattr(backend, "ui", None), "frame", None)  # MockUi / CAbiUi over gta6mod_mock.dll
    if draw is not None and not getattr(backend.ui, "is_mock", True):
        draw = None
    t = 0
    while t < ms:
        for ev in events:
            if ev.at == t:
                apply(backend, ev)
        sched.tick()
        if after_tick is not None:
            after_tick(t)
        backend.step(frame_ms)
        if draw is not None:
            draw()
        t += frame_ms
    return t
