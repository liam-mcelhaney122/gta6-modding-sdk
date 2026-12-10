"""The input layer's pure logic in Python: a line-for-line twin of ``sdk/runtime/src/g6_input_engine.h`` (the C
engine in ``gta6mod_mock.dll`` and ``gta6mod_runtime.dll``). The pure-Python mock backend uses it;
``sdk/tests/python/test_input.py`` runs the same scenarios through both engines. Contract: ``sdk/docs/input.md``;
LarpCity's page: ``docs/larp_input_page_v2.md``.

No host access here: the caller hands ``update`` one ``Raw`` per script tick.
"""
from __future__ import annotations

import math
from dataclasses import dataclass, field

from .joaat import joaat

# g6_status
OK, E_INVALID_ARG, E_NOT_ON_SCRIPT_THREAD, E_NOT_IMPLEMENTED, E_INTERNAL = 0, 1, 5, 8, 100

DIGITAL, ANALOG = 0, 1
MAX_PADS = 4
MAX_ACTIONS, MAX_BINDINGS, MAX_CHORD, MAX_OVERRIDES, MAX_CLAIM_MAP, MAX_CLAIM_ACTIONS = 256, 8, 4, 256, 64, 8
MAX_INJECTORS = 32
NAME_MAX = 63

GATE_UNFOCUSED, GATE_MENU, GATE_STOPPED, GATE_MODAL = 0x1, 0x2, 0x4, 0x8
MAX_MODALS = 8
MAX_KEYMAP_HOLDS = 8   # input ABI 1.2
CAP_CLAIM_PAGE, CAP_CLAIM_DISABLE, CAP_INJECT, CAP_HOST_KEYMAP, CAP_KEY_TAPS = 0x1, 0x2, 0x4, 0x8, 0x10

IN_BUTTON, IN_AXIS, IN_KEY = 1, 2, 3
SLOT_ANY = 0xFF

# G6_PAD_* (XInput wButtons values)
BUTTONS = {"UP": 0x0001, "DOWN": 0x0002, "LEFT": 0x0004, "RIGHT": 0x0008, "START": 0x0010, "BACK": 0x0020,
           "LS": 0x0040, "RS": 0x0080, "LB": 0x0100, "RB": 0x0200, "A": 0x1000, "B": 0x2000, "X": 0x4000, "Y": 0x8000}
_BUTTON_ORDER = ["A", "B", "X", "Y", "LB", "RB", "LS", "RS", "START", "BACK", "UP", "DOWN", "LEFT", "RIGHT"]
AXES = ["LT", "RT", "LS_UP", "LS_DOWN", "LS_LEFT", "LS_RIGHT", "RS_UP", "RS_DOWN", "RS_LEFT", "RS_RIGHT"]
AX_LT, AX_RT = 0, 1
TRIGGER_THRESHOLD = 0.12   # about XInput's XINPUT_GAMEPAD_TRIGGER_THRESHOLD (30/255); our choice
STICK_THRESHOLD = 0.50     # our choice
KEY_NAMES = {
    "BACKSPACE": 0x08, "TAB": 0x09, "ENTER": 0x0D, "PAUSE": 0x13, "CAPSLOCK": 0x14, "ESC": 0x1B, "SPACE": 0x20,
    "PGUP": 0x21, "PGDN": 0x22, "END": 0x23, "HOME": 0x24, "LEFT": 0x25, "UP": 0x26, "RIGHT": 0x27, "DOWN": 0x28,
    "INSERT": 0x2D, "DELETE": 0x2E, "NUM0": 0x60, "NUM1": 0x61, "NUM2": 0x62, "NUM3": 0x63, "NUM4": 0x64,
    "NUM5": 0x65, "NUM6": 0x66, "NUM7": 0x67, "NUM8": 0x68, "NUM9": 0x69, "NUMMUL": 0x6A, "NUMADD": 0x6B,
    "NUMSUB": 0x6D, "NUMDOT": 0x6E, "NUMDIV": 0x6F, "LSHIFT": 0xA0, "RSHIFT": 0xA1, "LCTRL": 0xA2, "RCTRL": 0xA3,
    "LALT": 0xA4, "RALT": 0xA5, "SEMICOLON": 0xBA, "EQUALS": 0xBB, "COMMA": 0xBC, "MINUS": 0xBD, "PERIOD": 0xBE,
    "SLASH": 0xBF, "GRAVE": 0xC0, "LBRACKET": 0xDB, "BACKSLASH": 0xDC, "RBRACKET": 0xDD, "QUOTE": 0xDE,
}
_KEY_BY_CODE = {v: k for k, v in KEY_NAMES.items()}

# LarpCity page (docs/larp_input_page_v2.md): GameInput button bits <-> G6_PAD_*
GI_BITS = {"START": 0x1, "BACK": 0x2, "A": 0x4, "B": 0x8, "X": 0x10, "Y": 0x20, "UP": 0x40, "DOWN": 0x80,
           "LEFT": 0x100, "RIGHT": 0x200, "LB": 0x400, "RB": 0x800, "LS": 0x1000, "RS": 0x2000}
PAGE_CLAIM_LT, PAGE_CLAIM_RT = 0x1, 0x2
PAGE_HOST_KEYMAP_OFF = 0x4   # extension 2: LarpCity's key-to-pad mapping steps aside


def f32(v: float) -> float:
    """Round to IEEE single precision, as the C engine stores values."""
    import struct
    return struct.unpack("<f", struct.pack("<f", v))[0]


def gi_from_xinput(x: int) -> int:
    return sum(GI_BITS[n] for n, b in BUTTONS.items() if x & b)


def xinput_from_gi(g: int) -> int:
    return sum(BUTTONS[n] for n, b in GI_BITS.items() if g & b)


def default_threshold(axis: int) -> float:
    return f32(TRIGGER_THRESHOLD if axis <= AX_RT else STICK_THRESHOLD)


@dataclass(frozen=True)
class Input:
    type: int
    slot: int
    code: int
    threshold: float = 0.0

    def same(self, o: "Input") -> bool:
        return self.type == o.type and self.slot == o.slot and self.code == o.code


def parse_input(tok: str) -> Input | None:
    name, gt, thr = tok.partition(">")
    up = name.upper()
    if up.startswith("KEY_") and len(up) > 4:
        if gt:
            return None
        k = up[4:]
        if len(k) == 1 and (k.isalpha() or k.isdigit()) and k.isascii():
            return Input(IN_KEY, 0, ord(k))
        if 2 <= len(k) <= 3 and k[0] == "F" and k[1:].isdigit() and 1 <= int(k[1:]) <= 24:
            return Input(IN_KEY, 0, 0x6F + int(k[1:]))
        if len(k) > 2 and k[:2] == "0X":
            if len(k) > 4:
                return None
            try:
                v = int(k[2:], 16)
            except ValueError:
                return None
            return Input(IN_KEY, 0, v) if 0x08 <= v <= 0xFE else None
        return Input(IN_KEY, 0, KEY_NAMES[k]) if k in KEY_NAMES else None
    if up.startswith("PAD") and len(up) > 4:
        p = up[3:]
        slot = SLOT_ANY
        if p[0] in "0123":
            slot, p = int(p[0]), p[1:]
        if len(p) < 2 or p[0] != "_":
            return None
        p = p[1:]
        if p in BUTTONS:
            return None if gt else Input(IN_BUTTON, slot, BUTTONS[p])
        if p in AXES:
            axis = AXES.index(p)
            t = default_threshold(axis)
            if gt:
                try:
                    v = float(thr)
                except ValueError:
                    return None
                if not (0.0 < v <= 1.0) or not thr:
                    return None
                t = f32(v)
            return Input(IN_AXIS, slot, axis, t)
    return None


def format_input(i: Input) -> str:
    slot = "" if i.type == IN_KEY or i.slot == SLOT_ANY else str(i.slot)
    if i.type == IN_BUTTON:
        name = next((n for n in _BUTTON_ORDER if BUTTONS[n] == i.code), "?")
        return f"PAD{slot}_{name}"
    if i.type == IN_AXIS:
        if i.threshold != default_threshold(i.code):
            return f"PAD{slot}_{AXES[i.code]}>{i.threshold:.2f}"
        return f"PAD{slot}_{AXES[i.code]}"
    c = i.code
    if ord("A") <= c <= ord("Z") or ord("0") <= c <= ord("9"):
        return f"KEY_{chr(c)}"
    if 0x70 <= c <= 0x87:
        return f"KEY_F{c - 0x6F}"
    if c in _KEY_BY_CODE:
        return f"KEY_{_KEY_BY_CODE[c]}"
    return f"KEY_0x{c:02X}"


@dataclass
class Binding:
    inputs: list[Input]
    armed: bool = False
    trig_was_down: bool = True   # a trigger already down when the binding appears counts only from its next press
    latched: bool = False

    @property
    def trigger(self) -> Input:
        return self.inputs[-1]


class BindingError(ValueError):
    pass


def parse_bindings(text: str | None) -> list[Binding]:
    """Raises BindingError with the C engine's reason."""
    t = (text or "").strip()
    if not t or t.lower() == "none":
        return []
    out: list[Binding] = []
    for part in t.split(","):
        toks = part.split("+")
        inputs: list[Input] = []
        for j, raw in enumerate(toks):
            tok = raw.strip()
            if not tok:
                if j == len(toks) - 1 and j > 0:
                    raise BindingError("binding ends with '+'")
                raise BindingError(f'empty input in "{part}"')
            if len(inputs) >= MAX_CHORD:
                raise BindingError(f"more than {MAX_CHORD} inputs in one binding")
            i = parse_input(tok)
            if i is None:
                raise BindingError(f'unknown input "{tok}"')
            if any(x.same(i) for x in inputs):
                raise BindingError(f'input "{tok}" twice in one binding')
            inputs.append(i)
        if not inputs:
            raise BindingError("empty binding")
        if len(out) >= MAX_BINDINGS:
            raise BindingError(f"more than {MAX_BINDINGS} bindings")
        out.append(Binding(inputs))
    return out


def format_bindings(bs: list[Binding]) -> str:
    return ", ".join("+".join(format_input(i) for i in b.inputs) for b in bs)


def canonical(text: str | None) -> str:
    return format_bindings(parse_bindings(text))


# ------------------------------------------------------------------ raw state
@dataclass
class Pad:
    connected: bool = False
    buttons: int = 0
    sequence: int = 0
    lt: float = 0.0
    rt: float = 0.0
    lx: float = 0.0
    ly: float = 0.0
    rx: float = 0.0
    ry: float = 0.0

    def axis(self, a: int) -> float:
        v = (self.lt, self.rt, self.ly, -self.ly, -self.lx, self.lx, self.ry, -self.ry, -self.rx, self.rx)[a]
        if not v > 0.0:
            return 0.0
        return min(v, 1.0)

    def gated(self) -> "Pad":
        return Pad(self.connected, 0, self.sequence)


@dataclass
class Raw:
    pads: list[Pad] = field(default_factory=lambda: [Pad() for _ in range(MAX_PADS)])
    page: Pad = field(default_factory=Pad)   # LarpCity's pad: counts for PAD_ (any slot) only
    keys: set[int] = field(default_factory=set)

    def copy(self) -> "Raw":
        return Raw([Pad(**vars(p)) for p in self.pads], Pad(**vars(self.page)), set(self.keys))


def value(r: Raw, i: Input) -> float:
    if i.type == IN_KEY:
        return 1.0 if i.code in r.keys else 0.0
    if i.type == IN_BUTTON:
        if i.slot != SLOT_ANY:
            p = r.pads[i.slot]
            return 1.0 if p.connected and p.buttons & i.code else 0.0
        if r.page.connected and r.page.buttons & i.code:
            return 1.0
        return 1.0 if any(p.connected and p.buttons & i.code for p in r.pads) else 0.0
    if i.slot != SLOT_ANY:
        p = r.pads[i.slot]
        return f32(p.axis(i.code)) if p.connected else 0.0
    best = 0.0
    for p in r.pads + [r.page]:
        if p.connected:
            best = max(best, f32(p.axis(i.code)))
    return best


def down(r: Raw, i: Input) -> bool:
    v = value(r, i)
    return v >= i.threshold if i.type == IN_AXIS else v >= 0.5


# ------------------------------------------------------------------ actions
@dataclass
class Action:
    gen: int
    kind: int
    name: str
    label: str
    defaults: str
    owner: object = None
    bindings: list[Binding] = field(default_factory=list)
    pressed: bool = False
    just_pressed: bool = False
    just_released: bool = False
    claimed: bool = False
    value: float = 0.0
    press_t: int = 0
    held_ms: int = 0


@dataclass
class ActionState:
    pressed: bool
    just_pressed: bool
    just_released: bool
    value: float
    claimed: bool
    held_ms: int
    frame: int


@dataclass
class ClaimEntry:
    input: Input
    token: str
    actions: list[int]
    text: str
    sticky: bool = False


def valid_name(s) -> bool:
    return isinstance(s, str) and 1 <= len(s) <= NAME_MAX and all(c in "abcdefghijklmnopqrstuvwxyz0123456789_.-" for c in s)


def parse_game_actions(text: str) -> list[int] | None:
    out = []
    for item in text.split(","):
        s = item.strip()
        if not s:
            continue
        if len(out) >= MAX_CLAIM_ACTIONS:
            return None
        if len(s) > 2 and s[:2].lower() == "0x":
            try:
                v = int(s, 16)
            except ValueError:
                return None
            if v > 0xFFFFFFFF or len(s) >= 16:
                return None
            out.append(v)
        elif len(s) > 6 and s[:6].upper() == "INPUT_" and all(c.isalnum() or c == "_" for c in s) and s.isascii():
            out.append(joaat(s))
        else:
            return None
    return out


class Engine:
    def __init__(self) -> None:
        self.slots: list[Action | None] = [None] * MAX_ACTIONS
        self.overrides: dict[str, str] = {}   # insertion order as the C table (removal: last moves in)
        self.claim_map: list[ClaimEntry] = []
        self.raw = Raw()
        self.phys = Raw()
        self.gate = 0
        self.frame = 0
        self.time_ms = 0
        self.next_gen = 1
        self.unsaved = False
        self.pc_buttons = 0
        self.pc_flags = 0
        self.pc_keys: set[int] = set()
        self.injectors: dict[str, tuple[Pad, int]] = {}
        self.modals: dict[str, object] = {}   # input ABI 1.1: owner -> the plugin that took it (insertion order)
        self.keymap: dict[str, object] = {}   # input ABI 1.2: owners holding the host keymap off

    # ids: gen << 9 | index + 1
    def _id(self, i: int) -> int:
        return (self.slots[i].gen << 9) | (i + 1)

    def get(self, aid: int) -> Action | None:
        i = (aid & 0x1FF) - 1
        if not 0 <= i < MAX_ACTIONS:
            return None
        a = self.slots[i]
        return a if a is not None and a.gen == aid >> 9 else None

    def _apply(self, a: Action, text: str) -> bool:
        try:
            a.bindings = parse_bindings(text)
            return True
        except BindingError:
            return False

    def register(self, name: str, kind: int, bindings: str | None, label: str | None = None,
                 owner=None) -> tuple[int, int, str]:
        """(status, id, error)."""
        if not valid_name(name) or kind not in (DIGITAL, ANALOG):
            return E_INVALID_ARG, 0, "bad descriptor (size, name [a-z0-9_.-]{1,63}, or kind)"
        try:
            canon = canonical(bindings)
        except BindingError as e:
            return E_INVALID_ARG, 0, str(e)
        idx = next((i for i, a in enumerate(self.slots) if a is not None and a.name == name), None)
        if idx is not None:
            a = self.slots[idx]
            if a.kind != kind:
                return E_INVALID_ARG, 0, f"'{name}' is registered with another kind"
        else:
            idx = next((i for i, a in enumerate(self.slots) if a is None), None)
            if idx is None:
                return E_INTERNAL, 0, f"action table full ({MAX_ACTIONS})"
            gen = self.next_gen & 0x7FFFFF
            self.next_gen += 1
            if not gen:
                gen = self.next_gen & 0x7FFFFF
                self.next_gen += 1
            a = Action(gen, kind, name, "", "")
            self.slots[idx] = a
        a.owner = owner
        a.label = (label or "")[:63]
        a.defaults = canon
        ov = self.overrides.get(a.name)
        if ov is None or not self._apply(a, ov):
            self._apply(a, a.defaults)
            if ov is None:
                self.unsaved = True
        a.pressed = a.just_pressed = a.just_released = False
        a.value = 0.0
        return OK, self._id(idx), ""

    def unregister(self, aid: int) -> int:
        a = self.get(aid)
        if a is None:
            return E_INVALID_ARG
        self.slots[(aid & 0x1FF) - 1] = None
        return OK

    def unregister_owner(self, owner) -> int:
        n = 0
        for i, a in enumerate(self.slots):
            if a is not None and a.owner is owner:
                self.slots[i] = None
                n += 1
        for name in [k for k, v in self.modals.items() if v is owner]:
            del self.modals[name]
        for name in [k for k, v in self.keymap.items() if v is owner]:
            del self.keymap[name]
        return n

    # -- the input modal (input ABI 1.1; g6_input_engine.h g6ie_modal_*)
    def modal_live(self, name: str) -> bool:
        """True when `name` (an action or injection source) reads live: no modal, or it belongs to a holder."""
        return not self.modals or any(_belongs(o, name) for o in self.modals)

    def modal_set(self, owner: str, active: bool, plugin=None) -> int:
        if not valid_name(owner):
            return E_INVALID_ARG
        if owner in self.modals:
            if not active:
                del self.modals[owner]
            return OK
        if not active:
            return OK
        if len(self.modals) >= MAX_MODALS:
            return E_INTERNAL
        self.modals[owner] = plugin
        return OK

    def modal_held(self, owner: str | None = None) -> int:
        return len(self.modals) if owner is None else int(owner in self.modals)

    # -- the host keymap (input ABI 1.2; g6_input_engine.h g6ie_keymap_*)
    def keymap_set(self, owner: str, active: bool, plugin=None) -> int:
        if not valid_name(owner):
            return E_INVALID_ARG
        if owner in self.keymap:
            if not active:
                del self.keymap[owner]
            return OK
        if not active:
            return OK
        if len(self.keymap) >= MAX_KEYMAP_HOLDS:
            return E_INTERNAL
        self.keymap[owner] = plugin
        return OK

    def keymap_held(self, owner: str | None = None) -> int:
        return len(self.keymap) if owner is None else int(owner in self.keymap)

    def keymap_live(self) -> bool:
        """Held, and the gate is not UNFOCUSED or STOPPED (the overlay menu and the modal keep it)."""
        return bool(self.keymap) and not self.gate & (GATE_UNFOCUSED | GATE_STOPPED)

    def find(self, name: str) -> int:
        for i, a in enumerate(self.slots):
            if a is not None and a.name == name:
                return self._id(i)
        return 0

    def _set_override(self, name: str, text: str | None) -> bool:
        if name in self.overrides:
            if text is not None:
                self.overrides[name] = text
            else:   # order does not matter: the file is written sorted by name
                del self.overrides[name]
            return True
        if text is None:
            return True
        if len(self.overrides) >= MAX_OVERRIDES:
            return False
        self.overrides[name] = text
        return True

    def rebind(self, aid: int, text: str | None) -> tuple[int, str]:
        a = self.get(aid)
        if a is None:
            return E_INVALID_ARG, ""
        if text is None:
            self._set_override(a.name, None)
            self._apply(a, a.defaults)
        else:
            try:
                canon = canonical(text)
            except BindingError as e:
                return E_INVALID_ARG, str(e)
            if not self._set_override(a.name, canon):
                return E_INTERNAL, ""
            self._apply(a, canon)
        self.unsaved = True
        return OK, ""

    def bindings_text(self, aid: int) -> str | None:
        a = self.get(aid)
        return None if a is None else format_bindings(a.bindings)

    def actions(self):
        return [a for a in self.slots if a is not None]

    # -- the frame
    def update(self, raw: Raw | None, gate: int, now_ms: int) -> None:
        self.phys = raw.copy() if raw is not None else Raw()
        self.raw = self.phys.copy()
        self.gate = gate
        if gate:
            self.raw.pads = [p.gated() for p in self.raw.pads]
            self.raw.page = self.raw.page.gated()
            self.raw.keys = set()
        self.frame += 1
        self.time_ms = now_ms
        r = self.raw
        chords: list[Binding] = []
        for a in self.actions():
            shut = bool(gate) or not self.modal_live(a.name)   # the gate, or the input modal of another owner
            for b in a.bindings:
                is_down = False if shut else down(r, b.trigger)
                held = all(down(r, m) for m in b.inputs[:-1])
                if not is_down:
                    b.armed = False
                    b.latched = False
                elif not b.trig_was_down:
                    b.armed = held
                elif not held:
                    b.armed = False
                b.trig_was_down = True if shut else is_down  # a trigger down when the gate opens needs a new press
                if b.armed and len(b.inputs) > 1 and len(chords) < 64:
                    chords.append(b)
        for a in self.actions():
            for b in a.bindings:
                if not b.armed or b.latched:
                    continue
                for c in chords:
                    if c is not b and c.trigger.same(b.trigger) and _strict_subset(b, c):
                        b.latched = True
                        break
        for a in self.actions():
            pressed = False
            val = 0.0
            for b in a.bindings:
                live = b.armed and not b.latched
                if live:
                    pressed = True
                if a.kind == ANALOG and self.modal_live(a.name):
                    v = 0.0
                    if (not b.latched) if len(b.inputs) == 1 else live:
                        v = value(r, b.trigger)
                    val = max(val, v)
            if a.kind == DIGITAL:
                val = 1.0 if pressed else 0.0
            a.just_pressed = pressed and not a.pressed
            a.just_released = not pressed and a.pressed
            if a.just_pressed:
                a.press_t = now_ms
            a.held_ms = now_ms - a.press_t if (pressed or a.just_released) else 0
            a.pressed = pressed
            a.value = val

    def state(self, aid: int) -> ActionState | None:
        a = self.get(aid)
        if a is None:
            return None
        return ActionState(a.pressed, a.just_pressed, a.just_released, a.value, a.claimed, a.held_ms, self.frame)

    def pad_state(self, slot: int | None) -> Pad:
        if slot is not None:
            p = self.raw.pads[slot]
            return Pad(**vars(p))
        out = Pad()
        for p in self.raw.pads + [self.raw.page]:
            if not p.connected:
                continue
            out.connected = True
            out.buttons |= p.buttons
            out.sequence = (out.sequence + p.sequence) & 0xFFFFFFFF
            for n in ("lt", "rt", "lx", "ly", "rx", "ry"):
                if abs(getattr(p, n)) > abs(getattr(out, n)):
                    setattr(out, n, getattr(p, n))
        return out

    def key_interest(self) -> set[int]:
        return {i.code for a in self.actions() for b in a.bindings for i in b.inputs if i.type == IN_KEY}

    # -- claims
    def claim_set(self, aid: int, active: bool) -> int:
        a = self.get(aid)
        if a is None:
            return E_INVALID_ARG
        a.claimed = bool(active)
        return OK

    def input_claimed(self, i: Input) -> bool:
        for a in self.actions():
            if not a.claimed or not self.modal_live(a.name):   # suspended under another owner's modal
                continue
            for b in a.bindings:
                for x in b.inputs:
                    if x.type == i.type and x.code == i.code and (
                            x.type == IN_KEY or x.slot == i.slot or SLOT_ANY in (x.slot, i.slot)):
                        return True
        return False

    def claim_disables(self) -> list[int]:
        out: list[int] = []
        for c in self.claim_map:
            claimed = self.input_claimed(c.input)
            is_down = down(self.phys, c.input)
            on = claimed or (c.sticky and is_down)
            c.sticky = on and is_down
            if on:
                for g in c.actions:
                    if g not in out:
                        out.append(g)
        return out

    def page_claims(self) -> bool:
        buttons, flags, keys = 0, 0, set()
        if not self.gate:
            for a in self.actions():
                if not a.claimed or not self.modal_live(a.name):   # suspended under another owner's modal
                    continue
                for b in a.bindings:
                    for i in b.inputs:
                        if i.type == IN_BUTTON:
                            buttons |= gi_from_xinput(i.code)
                        elif i.type == IN_AXIS and i.code == AX_LT:
                            flags |= PAGE_CLAIM_LT
                        elif i.type == IN_AXIS and i.code == AX_RT:
                            flags |= PAGE_CLAIM_RT
                        elif i.type == IN_KEY:
                            keys.add(i.code)
            down_gi, lt, rt = 0, 0.0, 0.0
            for p in self.phys.pads + [self.phys.page]:
                if p.connected:
                    down_gi |= gi_from_xinput(p.buttons)
                    lt, rt = max(lt, p.lt), max(rt, p.rt)
            buttons |= self.pc_buttons & down_gi
            if self.pc_flags & PAGE_CLAIM_LT and lt >= f32(TRIGGER_THRESHOLD):
                flags |= PAGE_CLAIM_LT
            if self.pc_flags & PAGE_CLAIM_RT and rt >= f32(TRIGGER_THRESHOLD):
                flags |= PAGE_CLAIM_RT
            keys |= {k for k in self.pc_keys if k in self.phys.keys}
        if self.keymap_live():
            flags |= PAGE_HOST_KEYMAP_OFF   # not sticky: the hold itself is the state
        keys = {k for k in keys if k >= 8}
        self.pc_buttons, self.pc_flags, self.pc_keys = buttons, flags, keys
        return bool(buttons or flags or keys)

    # -- injection
    def inject_set(self, source: str, pad: Pad | None) -> int:
        if not valid_name(source):
            return E_INVALID_ARG
        if pad is None:
            self.injectors.pop(source, None)
            return OK
        if source not in self.injectors and len(self.injectors) >= MAX_INJECTORS:
            return E_INTERNAL
        c = Pad(False, pad.buttons & 0xF3FF, 0, _clamp(pad.lt, 0, 1), _clamp(pad.rt, 0, 1), _clamp(pad.lx, -1, 1),
                _clamp(pad.ly, -1, 1), _clamp(pad.rx, -1, 1), _clamp(pad.ry, -1, 1))
        self.injectors[source] = (c, self.frame)
        return OK

    def inject_combined(self) -> tuple[bool, Pad]:
        out = Pad()
        any_ = False
        for name, (p, fr) in list(self.injectors.items()):
            if fr + 1 < self.frame:
                del self.injectors[name]
                continue
            if self.gate or not self.modal_live(name):   # gated, or another owner's modal: kept, not sent
                continue
            out.buttons |= p.buttons
            for n in ("lt", "rt", "lx", "ly", "rx", "ry"):
                if abs(getattr(p, n)) > abs(getattr(out, n)):
                    setattr(out, n, getattr(p, n))
            any_ = True
        if any_:
            any_ = bool(out.buttons) or any(getattr(out, n) != 0.0 for n in ("lt", "rt", "lx", "ly", "rx", "ry"))
        return any_, out

    # -- ini
    def ini_parse(self, text: str) -> tuple[int, str]:
        """(bad lines, first problem)."""
        bad, first = 0, ""
        self.overrides = {}
        self.claim_map = []
        sec = None
        if text.startswith("﻿"):
            text = text[1:]

        def fail(msg: str) -> None:
            nonlocal bad, first
            if not bad:
                first = msg
            bad += 1

        for n, line in enumerate(text.split("\n"), 1):
            s = line.strip(" \t\r\n")
            if not s or s[0] in ";#":
                continue
            if s[0] == "[":
                low = s.lower()
                sec = "b" if low == "[bindings]" else "c" if low == "[claim_actions]" else None
                continue
            if sec is None:
                continue
            if "=" not in s:
                fail(f"line {n}: no '='")
                continue
            key, _, val = s.partition("=")
            key, val = key.rstrip(" \t"), val.lstrip(" \t")
            if not key or len(key) >= 256 or len(val) >= 256:
                fail(f"line {n}: too long")
                continue
            if sec == "b":
                if not valid_name(key):
                    fail(f"line {n}: bad action name '{key}'")
                    continue
                try:
                    canon = canonical(val)
                except BindingError as e:
                    fail(f"line {n} ({key}): {e}")
                    continue
                if not self._set_override(key, canon):
                    fail(f"line {n}: too many lines")
            else:
                i = parse_input(key)
                if i is None:
                    fail(f"line {n}: unknown input '{key}'")
                    continue
                acts = parse_game_actions(val)
                if acts is None:
                    fail(f"line {n} ({key}): want INPUT_* names or 0x hashes, at most {MAX_CLAIM_ACTIONS}")
                    continue
                if len(self.claim_map) >= MAX_CLAIM_MAP:
                    fail(f"line {n}: too many claim lines")
                    continue
                self.claim_map.append(ClaimEntry(i, format_input(i), acts, val))
        for a in self.actions():
            ov = self.overrides.get(a.name)
            if ov is None or not self._apply(a, ov):
                self._apply(a, a.defaults)
                if ov is None:
                    self.unsaved = True
        return bad, first

    def ini_write(self) -> str:
        names = [a.name for a in self.slots if a is not None]
        names += [n for n in self.overrides if n not in names]
        names.sort()
        out = ["; gta6mod input bindings (sdk/docs/input.md). One line per mod action: name = bindings.\n"
               "; Bindings: comma-separated; a chord joins inputs with '+' (modifiers first). Inputs: PAD_A .. PAD_RB, PAD_LT>0.30,\n"
               "; PAD_LS_UP, PAD0_RB (one XInput slot), KEY_A, KEY_F5, KEY_LSHIFT, KEY_0x45. \"none\" = unbound.\n"
               "; Defaults are each mod's choice, not the game's (its own default buttons are unknown, G-096).\n"
               "[bindings]\n"]
        by_name = {a.name: a for a in self.actions()}
        for n in names:
            a = by_name.get(n)
            if a is not None:
                text = format_bindings(a.bindings) or "none"
                if a.label:
                    out.append(f"; {a.label} (default: {a.defaults or 'none'})\n")
                else:
                    out.append(f"; default: {a.defaults or 'none'}\n")
            else:
                text = self.overrides.get(n) or "none"
            out.append(f"{n} = {text}\n")
        out.append("\n; While a mod claims an action, the game actions listed for each of its inputs are disabled every tick\n"
                   "; (DISABLE_CONTROL_ACTION): INPUT = INPUT_NAME, 0xHASH. Which game action a pad button or key triggers is not\n"
                   "; known yet (gap G-096), so nothing is listed by default and a claim does not stop the game seeing the input.\n"
                   "[claim_actions]\n")
        for c in self.claim_map:
            out.append(f"{c.token} = {c.text}\n")
        return "".join(out)


def _belongs(owner: str, name: str) -> bool:
    return name == owner or name.startswith(owner + ".")


def _strict_subset(small: Binding, big: Binding) -> bool:
    if len(small.inputs) >= len(big.inputs):
        return False
    return all(any(m.same(k) for k in big.inputs[:-1]) for m in small.inputs[:-1])


def _clamp(v: float, lo: float, hi: float) -> float:
    v = float(v)
    if not math.isfinite(v) or abs(v) > 3.0e38:
        return 0.0
    return f32(min(max(v, lo), hi))
