"""gta6mod.input: mod-defined inputs from the host's pads and keys (sdk/docs/input.md).

    from gta6mod.input import Pad, Key, chord, threshold

    Pad.RB                       "PAD_RB"   (any pad; Pad.slot(0).RB is "PAD0_RB")
    Key.PGUP, Key["2"]           "KEY_PGUP", "KEY_2"
    Pad.LB + Pad.A               "PAD_LB+PAD_A"  (a chord: modifiers first, the trigger last); also chord(...)
    Pad.LT.at(0.3)               "PAD_LT>0.30"   (an axis pressed past 0.3); also threshold(Pad.LT, 0.3)

The script layer (``gta6mod.game.Mod.action``, ``on_action``, ``claim``, ``inject``) is the usual way in. This
module also holds the backends' input layers:

  ``PyInput``  the pure-Python engine (``input_engine.py``) over scripted host state: ``MockBackend.input``
  ``CInput``   ctypes over the C ABI table ``g6_input_api``: ``CAbiBackend.input`` (gta6mod_mock.dll or the
               runtime) and ``EmbeddedBackend.input`` (in game, through ``_g6.input_api()``)

Both offer the same methods; ``Scripted`` turns scenario events (``--press PAD_RB@MS``, ``--axis``, ``--focus``,
``--input-menu``, ``--larp-page``) into host state for either.
"""
from __future__ import annotations

import ctypes
from dataclasses import dataclass, field

from . import input_engine as E
from .input_engine import ActionState, Pad as PadState

__all__ = ["Pad", "Key", "PadBit", "Token", "chord", "threshold", "ActionState", "PadState", "PyInput", "CInput",
           "Scripted", "InputError", "CAP_CLAIM_PAGE", "CAP_CLAIM_DISABLE", "CAP_INJECT", "CAP_HOST_KEYMAP",
           "CAP_KEY_TAPS", "GATE_UNFOCUSED", "GATE_MENU", "GATE_STOPPED", "GATE_MODAL"]

CAP_CLAIM_PAGE, CAP_CLAIM_DISABLE, CAP_INJECT = E.CAP_CLAIM_PAGE, E.CAP_CLAIM_DISABLE, E.CAP_INJECT
CAP_HOST_KEYMAP, CAP_KEY_TAPS = E.CAP_HOST_KEYMAP, E.CAP_KEY_TAPS
GATE_UNFOCUSED, GATE_MENU, GATE_STOPPED, GATE_MODAL = E.GATE_UNFOCUSED, E.GATE_MENU, E.GATE_STOPPED, E.GATE_MODAL


class InputError(RuntimeError):
    pass


class Token(str):
    """A binding input token. ``a + b`` is the chord "a+b"; ``axis.at(0.3)`` sets an axis threshold."""

    def __add__(self, other) -> "Token":
        return Token(f"{self}+{other}")

    def at(self, value: float) -> "Token":
        return threshold(self, value)


def chord(*tokens) -> Token:
    return Token("+".join(str(t) for t in tokens))


def threshold(axis, value: float) -> Token:
    return Token(f"{axis}>{float(value):.2f}")


class _Pad:
    def __init__(self, prefix: str = "PAD") -> None:
        self._prefix = prefix
        for n in list(E.BUTTONS) + E.AXES:
            setattr(self, n, Token(f"{prefix}_{n}"))

    def slot(self, n: int) -> "_Pad":
        if n not in (0, 1, 2, 3):
            raise ValueError("pad slot 0..3")
        return _Pad(f"PAD{n}")


class _Key:
    def __getattr__(self, name: str) -> Token:
        if name.startswith("_"):
            raise AttributeError(name)
        return Token(f"KEY_{name}")

    def __getitem__(self, name) -> Token:
        return Token(f"KEY_{name}")


Pad = _Pad()
Key = _Key()


class PadBit:
    """G6_PAD_* bits of a pad state's ``buttons`` (XInput's values), for ``pad()`` and ``inject``."""
    UP, DOWN, LEFT, RIGHT, START, BACK, LS, RS = 0x1, 0x2, 0x4, 0x8, 0x10, 0x20, 0x40, 0x80
    LB, RB, A, B, X, Y = 0x100, 0x200, 0x1000, 0x2000, 0x4000, 0x8000


# ------------------------------------------------------------------ scripted host state (offline)
@dataclass
class _Held:
    input: E.Input
    until: int


@dataclass
class _Ramp:
    input: E.Input
    start_v: float
    end_v: float
    start: int
    dur: int


@dataclass
class Scripted:
    """Scenario events -> host state: the rules of runtime/src/mock_world.cpp (held until MS+HOLD, released on the
    first tick at or after it; a pressed trigger is fully in; ramps move to the next tick's time after each step)."""
    held: list[_Held] = field(default_factory=list)
    ramps: list[_Ramp] = field(default_factory=list)
    axis: list[list[float]] = field(default_factory=lambda: [[0.0] * len(E.AXES) for _ in range(E.MAX_PADS)])
    gate: int = 0

    @staticmethod
    def slot_of(i: E.Input) -> int:
        return 0 if i.slot == E.SLOT_ANY else i.slot

    def press(self, token: str, hold_ms: int, now: int) -> None:
        i = E.parse_input(token)
        if i is None:
            raise ValueError(f"unknown input {token!r}")
        for h in self.held:
            if h.input.same(i):
                h.until = now + hold_ms
                return
        self.held.append(_Held(i, now + hold_ms))

    def set_axis(self, token: str, start_v: float, end_v: float, dur: int, now: int) -> None:
        i = E.parse_input(token)
        if i is None or i.type != E.IN_AXIS:
            raise ValueError(f"not an axis: {token!r}")
        self.ramps = [r for r in self.ramps if not r.input.same(i)]
        self.ramps.append(_Ramp(i, start_v, end_v, now, dur))
        self.run_ramps(now)

    def run_ramps(self, now: int) -> None:
        keep = []
        for r in self.ramps:
            f = 1.0 if r.dur == 0 or now >= r.start + r.dur else (now - r.start) / r.dur
            self.axis[self.slot_of(r.input)][r.input.code] = E.f32(r.start_v + (r.end_v - r.start_v) * f)
            if f < 1.0:
                keep.append(r)
        self.ramps = keep

    def after_step(self, now: int) -> None:
        self.held = [h for h in self.held if h.until > now]
        self.run_ramps(now)

    def pads(self) -> list[PadState | None]:
        out: list[PadState | None] = []
        for s in range(E.MAX_PADS):
            ax = list(self.axis[s])
            p = PadState(connected=True)
            for h in self.held:
                if self.slot_of(h.input) != s:
                    continue
                if h.input.type == E.IN_BUTTON:
                    p.buttons |= h.input.code
                elif h.input.type == E.IN_AXIS:
                    ax[h.input.code] = 1.0
            p.lt, p.rt = ax[0], ax[1]
            p.ly, p.lx = E.f32(ax[2] - ax[3]), E.f32(ax[5] - ax[4])
            p.ry, p.rx = E.f32(ax[6] - ax[7]), E.f32(ax[9] - ax[8])
            used = s == 0 or any(h.input.type != E.IN_KEY and self.slot_of(h.input) == s for h in self.held) or any(ax)
            out.append(p if used else None)
        return out

    def keys(self) -> set[int]:
        return {h.input.code for h in self.held if h.input.type == E.IN_KEY}


# ------------------------------------------------------------------ the simulated LarpCity page (pure Python)
@dataclass
class PageSim:
    """The mod-written fields of docs/larp_input_page_v2.md, as the runtime writes them."""
    claim_buttons: int = 0
    claim_flags: int = 0
    claim_keys: set[int] = field(default_factory=set)
    claim_heartbeat: int = 0
    inject_seq: int = 0
    inject_buttons: int = 0
    inject_axes: tuple = (0.0,) * 6
    inject_slot: int = 0
    claims_live: bool = False
    inject_live: bool = False
    ext_version: int = 1                                   # 2: HOST_KEYMAP_OFF and keys_pressed (input ABI 1.2)
    keys_pressed: set[int] = field(default_factory=set)    # 0x100: what LarpCity's poll saw go down (taps)

    def take_taps(self) -> set[int]:
        """The runtime's side of keys_pressed: taken (and cleared) once per snapshot; mouse buttons are ignored."""
        if self.ext_version < 2:
            return set()
        taps, self.keys_pressed = {k for k in self.keys_pressed if k >= 8}, set()
        return taps

    def write_claims(self, e: E.Engine) -> None:
        flags = e.pc_flags if self.ext_version >= 2 else e.pc_flags & ~E.PAGE_HOST_KEYMAP_OFF
        any_ = bool(e.pc_buttons or flags or e.pc_keys)
        if not any_ and not self.claims_live:
            return
        self.claim_buttons, self.claim_flags, self.claim_keys = e.pc_buttons, flags, set(e.pc_keys)
        if any_:
            self.claim_heartbeat = (self.claim_heartbeat + 1) & 0xFFFFFFFF
        self.claims_live = any_

    def write_inject(self, pad: PadState, active: bool) -> None:
        if not active and not self.inject_live:
            return
        seq = self.inject_seq + (self.inject_seq & 1)
        self.inject_buttons = E.gi_from_xinput(pad.buttons) if active else 0
        self.inject_axes = (pad.lt, pad.rt, pad.lx, pad.ly, pad.rx, pad.ry) if active else (0.0,) * 6
        self.inject_slot = 0
        self.inject_seq = (seq + 2) & 0xFFFFFFFF
        self.inject_live = active


class PyInput:
    """The input layer of ``MockBackend``: the Python engine over ``Scripted`` state. The snapshot of a tick is
    taken at its first query (or in ``end_tick`` when nothing asked), so every query of a tick sees one frame."""

    DISABLE_CONTROL_ACTION = 0xFE99B66D079CF6BC

    def __init__(self, backend) -> None:
        self.backend = backend
        self.engine = E.Engine()
        self.scripted = Scripted()
        self.page: PageSim | None = None
        self.ini_path: str | None = None
        self.disables = 0
        self._snap_at: int | None = None
        self.in_frame = lambda: False   # MockBackend wires its UI's in_frame

    available = True

    # -- frame
    def _raw(self) -> E.Raw:
        r = E.Raw()
        for s, p in enumerate(self.scripted.pads()):
            r.pads[s] = p if p is not None else PadState()
        r.keys = self.scripted.keys()
        if self.page is not None:
            r.keys |= self.page.take_taps()   # extension 2: a tap reads down for one frame, as the runtime
        return r

    def ensure(self) -> None:
        now = self.backend.now_ms()
        if self._snap_at != now:
            self._snap_at = now
            self.engine.update(self._raw(), self.scripted.gate, now)

    def _query(self) -> None:
        if self.in_frame():
            raise InputError("input queries are refused inside a ui frame function (status 5)")
        self.ensure()

    def end_tick(self) -> None:
        """After the tick's scripts (MockBackend.step): claims and injection to the page, the claim fallback."""
        self.ensure()
        e = self.engine
        if self.page is not None:
            e.page_claims()
            self.page.write_claims(e)
            active, pad = e.inject_combined()
            self.page.write_inject(pad, active)
        else:
            e.inject_combined()
        if not e.gate:
            for a in e.claim_disables():
                self.disables += 1
                if self.DISABLE_CONTROL_ACTION in self.backend.handlers:
                    self.backend.invoke(self.DISABLE_CONTROL_ACTION, [0, a, 0])

    # -- API (the g6_input_api methods)
    def caps(self) -> int:
        return (E.CAP_CLAIM_PAGE | E.CAP_INJECT if self.page is not None else 0) | (
            E.CAP_HOST_KEYMAP | E.CAP_KEY_TAPS if self.page is not None and self.page.ext_version >= 2 else 0) | (
            E.CAP_CLAIM_DISABLE if self.engine.claim_map else 0)

    def register(self, name: str, kind: int, bindings: str, label: str | None = None) -> int:
        st, aid, err = self.engine.register(name, kind, bindings, label)
        if st != E.OK:
            self.backend.log("ERROR", "input", err)
            raise InputError(f"input register {name!r}: {err}")
        return aid

    def find(self, name: str) -> int:
        return self.engine.find(name)

    def unregister(self, aid: int) -> bool:
        return self.engine.unregister(aid) == E.OK

    def state(self, aid: int) -> ActionState:
        self._query()
        s = self.engine.state(aid)
        if s is None:
            raise InputError(f"no input action {aid}")
        return s

    def bindings(self, aid: int) -> str | None:
        return self.engine.bindings_text(aid)

    def rebind(self, aid: int, text: str | None) -> bool:
        st, err = self.engine.rebind(aid, text)
        if st != E.OK and err:
            self.backend.log("WARN", "input", err)
        return st == E.OK

    def load(self) -> bool:
        if not self.ini_path:
            return False
        try:
            with open(self.ini_path, encoding="utf-8") as f:
                text = f.read()
        except OSError:
            return False
        bad, first = self.engine.ini_parse(text)
        if bad:
            self.backend.log("WARN", "input", f"{self.ini_path}: {bad} bad line(s) skipped; first: {first}")
        return True

    def save(self) -> bool:
        if not self.ini_path:
            return False
        with open(self.ini_path, "w", encoding="utf-8", newline="\n") as f:
            f.write(self.engine.ini_write())
        self.engine.unsaved = False
        return True

    def claim(self, aid: int, active: bool) -> bool:
        return self.engine.claim_set(aid, active) == E.OK

    def pad(self, slot: int | None = None) -> PadState:
        self._query()
        return self.engine.pad_state(slot)

    def key(self, vk: int) -> bool:
        self._query()
        return vk in self.engine.raw.keys

    def frame(self) -> dict:
        self._query()
        e = self.engine
        return {"gate": e.gate | (E.GATE_MODAL if e.modals else 0), "frame": e.frame, "time_ms": e.time_ms,
                "pads": sum(1 << s for s, p in enumerate(e.raw.pads) if p.connected),
                "sources": 0x8 | 0x2 | (0x4 if self.page is not None else 0)}

    def inject(self, source: str, pad: PadState | None) -> bool:
        self._query()
        if self.page is None:
            return False
        return self.engine.inject_set(source, pad) == E.OK

    # input ABI 1.1: the input modal (sdk/docs/input.md, "Modal")
    has_modal = True

    def modal(self, owner: str, active: bool) -> bool:
        return self.engine.modal_set(owner, bool(active)) == E.OK

    def modal_held(self, owner: str | None = None) -> int:
        return self.engine.modal_held(owner)

    # input ABI 1.2: the host keymap (sdk/docs/input.md, "Host keymap")
    has_host_keymap = True

    def host_keymap(self, owner: str, active: bool) -> bool:
        return self.engine.keymap_set(owner, bool(active)) == E.OK

    def host_keymap_held(self, owner: str | None = None) -> int:
        return self.engine.keymap_held(owner)

    # -- offline controls
    def set_page(self, present: bool) -> None:
        if present and self.page is None:
            self.page = PageSim()
        elif not present:
            self.page = None

    def set_page_version(self, ext_version: int) -> None:
        if self.page is not None:
            self.page.ext_version = int(ext_version)

    def page_tap(self, vk: int) -> None:
        """LarpCity's poll saw `vk` go down (extension 2 keys_pressed)."""
        if self.page is not None and 0 <= vk < 256:
            self.page.keys_pressed.add(vk)

    def configure(self, ini_path: str | None) -> None:
        self.ini_path = ini_path
        if ini_path:
            self.load()


# ------------------------------------------------------------------ ctypes over g6_input_api
class G6PadState(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("connected", ctypes.c_uint32), ("buttons", ctypes.c_uint32),
                ("sequence", ctypes.c_uint32), ("lt", ctypes.c_float), ("rt", ctypes.c_float), ("lx", ctypes.c_float),
                ("ly", ctypes.c_float), ("rx", ctypes.c_float), ("ry", ctypes.c_float)]


class G6InputActionDesc(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("kind", ctypes.c_uint32), ("name", ctypes.c_char_p),
                ("bindings", ctypes.c_char_p), ("label", ctypes.c_char_p)]


class G6InputActionState(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("pressed", ctypes.c_uint32), ("just_pressed", ctypes.c_uint32),
                ("just_released", ctypes.c_uint32), ("value", ctypes.c_float), ("claimed", ctypes.c_uint32),
                ("held_ms", ctypes.c_uint64), ("frame", ctypes.c_uint64)]


class G6InputFrame(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("gate", ctypes.c_uint32), ("pads", ctypes.c_uint32),
                ("sources", ctypes.c_uint32), ("frame", ctypes.c_uint64), ("time_ms", ctypes.c_uint64)]


_st = ctypes.c_int
_u32 = ctypes.c_uint32


class G6InputApi(ctypes.Structure):
    _fields_ = [
        ("size", _u32), ("abi_major", ctypes.c_uint16), ("abi_minor", ctypes.c_uint16),
        ("frame_info", ctypes.CFUNCTYPE(_st, ctypes.POINTER(G6InputFrame))),
        ("pad_state", ctypes.CFUNCTYPE(_st, _u32, ctypes.POINTER(G6PadState))),
        ("key_down", ctypes.CFUNCTYPE(ctypes.c_int32, _u32)),
        ("action_register", ctypes.CFUNCTYPE(_st, ctypes.POINTER(G6InputActionDesc), ctypes.POINTER(_u32))),
        ("action_find", ctypes.CFUNCTYPE(_st, ctypes.c_char_p, ctypes.POINTER(_u32))),
        ("action_unregister", ctypes.CFUNCTYPE(_st, _u32)),
        ("action_state", ctypes.CFUNCTYPE(_st, _u32, ctypes.POINTER(G6InputActionState))),
        ("action_bindings", ctypes.CFUNCTYPE(_st, _u32, ctypes.c_char_p, ctypes.c_size_t)),
        ("action_rebind", ctypes.CFUNCTYPE(_st, _u32, ctypes.c_char_p)),
        ("config_load", ctypes.CFUNCTYPE(_st)),
        ("config_save", ctypes.CFUNCTYPE(_st)),
        ("claim_set", ctypes.CFUNCTYPE(_st, _u32, ctypes.c_int32)),
        ("caps", ctypes.CFUNCTYPE(_u32)),
        ("inject_set", ctypes.CFUNCTYPE(_st, ctypes.c_char_p, ctypes.POINTER(G6PadState))),
        # input ABI 1.1
        ("modal_set", ctypes.CFUNCTYPE(_st, ctypes.c_char_p, ctypes.c_int32)),
        ("modal_held", ctypes.CFUNCTYPE(ctypes.c_int32, ctypes.c_char_p)),
        # input ABI 1.2
        ("host_keymap_set", ctypes.CFUNCTYPE(_st, ctypes.c_char_p, ctypes.c_int32)),
        ("host_keymap_held", ctypes.CFUNCTYPE(ctypes.c_int32, ctypes.c_char_p)),
    ]


INPUT_API_SIZE_1_0 = G6InputApi.modal_set.offset   # what an input ABI 1.0 runtime has
INPUT_API_SIZE_1_1 = G6InputApi.host_keymap_set.offset   # what an input ABI 1.1 runtime has


INPUT_ABI_MAJOR = 1


class CInput:
    """The C table. ``table`` is a G6InputApi (from the host table, or ctypes.from_address of _g6.input_api())."""

    def __init__(self, table: G6InputApi, keep=None) -> None:
        self.t = table
        self._keep = keep

    available = True

    @classmethod
    def from_address(cls, addr: int) -> "CInput | None":
        if not addr:
            return None
        t = G6InputApi.from_address(addr)
        if t.abi_major != INPUT_ABI_MAJOR or t.size < INPUT_API_SIZE_1_0:
            return None
        return cls(t)

    def _check(self, st: int, what: str) -> None:
        if st != 0:
            raise InputError(f"{what}: status {st}")

    def caps(self) -> int:
        return int(self.t.caps())

    def register(self, name: str, kind: int, bindings: str, label: str | None = None) -> int:
        d = G6InputActionDesc(ctypes.sizeof(G6InputActionDesc), kind, name.encode(), str(bindings).encode(),
                              label.encode() if label else None)
        out = _u32()
        self._check(self.t.action_register(ctypes.byref(d), ctypes.byref(out)), f"input register {name!r} (see the log)")
        return out.value

    def find(self, name: str) -> int:
        out = _u32()
        return out.value if self.t.action_find(name.encode(), ctypes.byref(out)) == 0 else 0

    def unregister(self, aid: int) -> bool:
        return self.t.action_unregister(aid) == 0

    def state(self, aid: int) -> ActionState:
        s = G6InputActionState()
        s.size = ctypes.sizeof(s)
        self._check(self.t.action_state(aid, ctypes.byref(s)), "input state")
        return ActionState(bool(s.pressed), bool(s.just_pressed), bool(s.just_released), s.value, bool(s.claimed),
                           int(s.held_ms), int(s.frame))

    def bindings(self, aid: int) -> str | None:
        buf = ctypes.create_string_buffer(512)
        return buf.value.decode() if self.t.action_bindings(aid, buf, 512) == 0 else None

    def rebind(self, aid: int, text: str | None) -> bool:
        return self.t.action_rebind(aid, text.encode() if text is not None else None) == 0

    def load(self) -> bool:
        return self.t.config_load() == 0

    def save(self) -> bool:
        return self.t.config_save() == 0

    def claim(self, aid: int, active: bool) -> bool:
        return self.t.claim_set(aid, 1 if active else 0) == 0

    def pad(self, slot: int | None = None) -> PadState:
        p = G6PadState()
        p.size = ctypes.sizeof(p)
        self._check(self.t.pad_state(0xFFFFFFFF if slot is None else slot, ctypes.byref(p)), "input pad")
        return PadState(bool(p.connected), p.buttons, p.sequence, p.lt, p.rt, p.lx, p.ly, p.rx, p.ry)

    def key(self, vk: int) -> bool:
        return self.t.key_down(vk) != 0

    def frame(self) -> dict:
        f = G6InputFrame()
        f.size = ctypes.sizeof(f)
        self._check(self.t.frame_info(ctypes.byref(f)), "input frame")
        return {"gate": f.gate, "frame": f.frame, "time_ms": f.time_ms, "pads": f.pads, "sources": f.sources}

    def inject(self, source: str, pad: PadState | None) -> bool:
        if pad is None:
            return self.t.inject_set(source.encode(), None) == 0
        p = G6PadState(ctypes.sizeof(G6PadState), 0, int(pad.buttons), 0, pad.lt, pad.rt, pad.lx, pad.ly, pad.rx, pad.ry)
        return self.t.inject_set(source.encode(), ctypes.byref(p)) == 0

    @property
    def has_modal(self) -> bool:
        """Input ABI 1.1 (the modal calls); False on an older runtime."""
        return self.t.size >= INPUT_API_SIZE_1_1 and bool(self.t.modal_set) and bool(self.t.modal_held)

    def modal(self, owner: str, active: bool) -> bool:
        if not self.has_modal:
            raise InputError("input modal: the runtime predates input ABI 1.1")
        return self.t.modal_set(owner.encode(), 1 if active else 0) == 0

    def modal_held(self, owner: str | None = None) -> int:
        if not self.has_modal:
            return 0
        return int(self.t.modal_held(owner.encode() if owner is not None else None))

    @property
    def has_host_keymap(self) -> bool:
        """Input ABI 1.2 (the host keymap calls); False on an older runtime."""
        return self.t.size >= ctypes.sizeof(G6InputApi) and bool(self.t.host_keymap_set) and bool(self.t.host_keymap_held)

    def host_keymap(self, owner: str, active: bool) -> bool:
        if not self.has_host_keymap:
            raise InputError("host keymap: the runtime predates input ABI 1.2")
        return self.t.host_keymap_set(owner.encode(), 1 if active else 0) == 0

    def host_keymap_held(self, owner: str | None = None) -> int:
        if not self.has_host_keymap:
            return 0
        return int(self.t.host_keymap_held(owner.encode() if owner is not None else None))
