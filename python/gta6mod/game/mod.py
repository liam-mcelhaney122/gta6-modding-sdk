"""Mod structure: loops, timers, key bindings and toggles on top of ``gta6mod.script``.

    from gta6mod.game import Mod, player, Control

    m = Mod("god_mode")
    god = m.toggle(Control.DETONATE)

    @god.on_enable
    def _():
        player.ped().set_invincible(True)

    @m.every(250, when=god)
    def top_up():
        ped = player.ped()
        if ped.health < ped.max_health:
            ped.heal()

Hotkeys (rules in ``hotkeys.py``): ``on_key`` fires on press, ``on_release`` on release (``max_ms`` makes it
a tap), ``on_hold`` after the action is held ``ms`` (``repeat_ms`` repeats it). ``mods`` adds modifier
actions that must be held, and the most specific chord wins:

    @m.on_key(Control.CONTEXT, mods=Control.SPRINT)        # SPRINT + CONTEXT
    @m.on_hold(Control.CONTEXT, 800)                        # hold CONTEXT 0.8 s
    @m.on_release(Control.CONTEXT, max_ms=250)              # tap CONTEXT
    m.block(Control.ATTACK, Control.AIM, when=menu_open)    # disabled every tick while menu_open is on

Every handler may be a plain function or a generator function (to ``yield wait(ms)`` or
``yield from`` a helper). A key handler that is a generator runs as its own script, so it never
delays other key bindings. Toggle and ``on_stop`` callbacks must be plain functions, because
``stop()`` runs them outside any script.

Mod input (sdk/docs/input.md): actions of the host's pads and keys, defined by the mod, rebindable in
gta6mod_input.ini:

    up = m.action("shift_up", default=Pad.RB, key=Key["2"])     # registered as "<mod>.shift_up"
    @m.on_action(up)                                              # also on="release", on="hold", ms=...
    def _(): ...
    m.claim(up, when=lambda: player.ped().in_vehicle())          # held back from the game while true
    m.inject(buttons=PadBit.A, rt=0.5)                            # pad input the game sees (this tick and the next)

A game-style menu (``gta6mod.menu``, drawn by the game through ``gta6mod.draw``): ``menu = m.menu("Trainer")``, then
``menu.begin()`` ... ``menu.end()`` in a ``loop``; its keys are released when the mod stops.

``stop()`` also runs when the host raises its stop event (``Scheduler.stop()`` / ``script.shutdown()``,
called when the scripts are unloaded), so toggles are switched off without the mod calling it.
"""
from __future__ import annotations

import inspect
from typing import Callable

from .. import runtime as _rt
from .. import script as _script
from ..input import InputError, PadState
from .actions import Triggers
from .core import log as _log
from .core import now, wait
from .hotkeys import HOLD, PRESS, RELEASE, Block, Hotkey, Hotkeys
from .world import controls


def _input():
    inp = getattr(_rt.current().backend, "input", None)
    if inp is None:
        raise InputError("this runtime has no input layer (older than API 0.5)")
    return inp


def _tokens(v) -> list[str]:
    if v is None:
        return []
    if isinstance(v, str):
        return [str(v)]
    return [str(x) for x in v]


class Action:
    """A named mod input action (``Mod.action``). Reads are this tick's frame."""

    def __init__(self, aid: int, name: str, analog: bool):
        self.id, self.name, self.analog = aid, name, analog

    def _s(self):
        return _input().state(self.id)

    @property
    def pressed(self) -> bool:
        return self._s().pressed

    @property
    def just_pressed(self) -> bool:
        return self._s().just_pressed

    @property
    def just_released(self) -> bool:
        return self._s().just_released

    @property
    def value(self) -> float:
        """Digital: 0.0 or 1.0; analog: 0..1 (a bound button or key gives 1.0)."""
        return self._s().value

    @property
    def held_ms(self) -> int:
        """Pressed: ms since the press began; on the release tick: the length of that press."""
        return self._s().held_ms

    @property
    def claimed(self) -> bool:
        return self._s().claimed

    @property
    def bindings(self) -> str | None:
        return _input().bindings(self.id)

    def rebind(self, text: str | None) -> bool:
        """Bindings text in force from the next tick (None: the defaults); saved with ``gta6mod.input`` save."""
        return _input().rebind(self.id, text)

    def __repr__(self) -> str:
        return f"<Action {self.name}>"


class Claim:
    __slots__ = ("actions", "when", "on")

    def __init__(self, actions, when):
        self.actions, self.when, self.on = actions, when, False

    def active(self) -> bool:
        if self.when is None:
            return True
        return bool(self.when()) if callable(self.when) else bool(self.when)


class Toggle:
    """An on/off switch bound to a key. Flip it with the key, or call ``set`` / ``flip``."""

    def __init__(self, mod: "Mod", key, label: str | None):
        self.mod = mod
        self.key = key
        self.label = label or mod.name
        self.on = False
        self._enable: list[Callable[[], None]] = []
        self._disable: list[Callable[[], None]] = []

    def on_enable(self, fn: Callable[[], None]) -> Callable[[], None]:
        self._enable.append(fn)
        return fn

    def on_disable(self, fn: Callable[[], None]) -> Callable[[], None]:
        self._disable.append(fn)
        return fn

    def set(self, on: bool) -> None:
        on = bool(on)
        if on == self.on:
            return
        self.on = on
        for fn in (self._enable if on else self._disable):
            fn()

    def flip(self) -> None:
        self.set(not self.on)

    def __bool__(self) -> bool:
        return self.on


def _run(fn, *args):
    """Call a handler; if it is a generator function, return its generator for ``yield from``."""
    r = fn(*args)
    return r if inspect.isgenerator(r) else None


class Mod:
    """A named mod. Registers its scripts on the default scheduler under ``<name>.<part>``."""

    def __init__(self, name: str, scheduler: _script.Scheduler | None = None):
        self.name = name
        self._sched = scheduler or _script.scheduler()
        self._scripts: list[str] = []
        self._hotkeys = Hotkeys()
        self._blocks: list[Block] = []
        self._key_seq = 0
        self._key_scripts: set[str] = set()
        self._toggles: list[Toggle] = []
        self._stop: list[Callable[[], None]] = []
        self._input_registered = False
        self._triggers = Triggers()
        self._actions: list[Action] = []
        self._claims: list[Claim] = []
        self._injecting = False
        self._modal = False
        self._keymap = False
        self._holds: list = []
        self._observed_granted = False
        self.stopped = False
        self._sched.on_stop(self.stop)  # the host's stop event (unload) stops the mod

    # -- logging ----------------------------------------------------------------
    def log(self, message: str) -> None:
        _log(message, "INFO", self.name)

    def warn(self, message: str) -> None:
        _log(message, "WARN", self.name)

    def error(self, message: str) -> None:
        _log(message, "ERROR", self.name)

    # -- scripts ----------------------------------------------------------------
    def _add(self, part: str, fn: Callable) -> None:
        name = f"{self.name}.{part}"
        k = 2
        while name in self._scripts:
            name = f"{self.name}.{part}{k}"
            k += 1
        self._sched.add(name, fn)
        self._scripts.append(name)

    def loop(self, fn: Callable) -> Callable:
        """Decorator: run ``fn`` as its own script (generator: runs once, may loop; plain: every tick)."""
        self._add(fn.__name__, fn)
        return fn

    def every(self, ms: int, when: Toggle | None = None):
        """Decorator: call ``fn`` every ``ms`` of game time, only while ``when`` is on (if given)."""
        def deco(fn: Callable) -> Callable:
            def runner():
                while True:
                    if when is None or when.on:
                        g = _run(fn)
                        if g is not None:
                            yield from g
                    yield wait(ms)
            self._add(fn.__name__, runner)
            return fn
        return deco

    def on_key(self, key, pad: int = 0, mods=None):
        """Decorator: call ``fn`` when ``key`` is just pressed on ``pad`` while every action in ``mods`` is held."""
        def deco(fn: Callable) -> Callable:
            self._bind(PRESS, key, pad, mods, fn)
            return fn
        return deco

    def on_release(self, key, pad: int = 0, mods=None, max_ms: int | None = None):
        """Decorator: call ``fn`` when ``key`` is just released; with ``max_ms``, only after a press of at most
        ``max_ms`` (a tap)."""
        def deco(fn: Callable) -> Callable:
            self._bind(RELEASE, key, pad, mods, fn, ms=max_ms)
            return fn
        return deco

    def on_hold(self, key, ms: int, pad: int = 0, mods=None, repeat_ms: int | None = None):
        """Decorator: call ``fn`` once ``key`` has been held ``ms`` (then every ``repeat_ms`` while held)."""
        def deco(fn: Callable) -> Callable:
            self._bind(HOLD, key, pad, mods, fn, ms=ms, repeat_ms=repeat_ms)
            return fn
        return deco

    def toggle(self, key, label: str | None = None, pad: int = 0, mods=None) -> Toggle:
        """An on/off switch flipped by ``key``; ``key=None``: no key, only ``set``/``flip`` (e.g. from a
        ``gta6mod.ui`` menu through ``ui.defer``)."""
        t = Toggle(self, key, label)
        self._toggles.append(t)
        if key is not None:
            self._bind(PRESS, key, pad, mods, t.flip)
        return t

    def block(self, *actions, pad: int = 0, when=None) -> Block:
        """Disable ``actions`` on ``pad`` every tick while ``when`` is truthy (a ``Toggle``, a callable, or None
        for always). The mod's own bindings are read before the disable each tick; other scripts and the game
        see the actions disabled for the rest of that frame [GTA V semantics, not verified on GTA VI]."""
        b = Block(actions, pad, when)
        self._blocks.append(b)
        self._ensure_input()
        return b

    def on_stop(self, fn: Callable[[], None]) -> Callable[[], None]:
        self._stop.append(fn)
        return fn

    # -- status opt-in (sdk/docs/race.md, "Status opt-in"; G-085) ---------------------------------------------
    def allow_observed(self, *natives) -> int:
        """Opt this mod in to calling the listed natives while their re-db status is ``observed`` (located
        statically, not verified live), on a runtime started without ``allow_unverified``.

        Each argument is a native name ``"NAMESPACE.NAME"`` as in ``natives.BY_HASH`` (e.g.
        ``"TASK.REQUEST_WAYPOINT_RECORDING"``), a 64-bit native hash, or an iterable of those (the helper
        modules' ``NATIVES`` tuples). A name that is not in the generated table, or a native whose status is not
        ``observed`` (an ``unverified`` GTA V seed guess), is refused with ``ValueError``: nothing is granted then.
        The grant lasts until the mod stops (after its ``on_stop`` cleanup ran). It is the mod's explicit choice;
        the global policy is unchanged. Returns how many natives the mod's grant now holds.
        """
        from ..natives import BY_HASH
        by_name = {f"{ns}.{nm}": h for h, (ns, nm, _sig, _st) in BY_HASH.items()}
        hashes: set[int] = set()

        def take(item) -> None:
            if isinstance(item, str):
                h = by_name.get(item)
                if h is None:
                    raise ValueError(f"allow_observed: unknown native {item!r} (expected 'NAMESPACE.NAME')")
            elif isinstance(item, int) and not isinstance(item, bool):
                h = item & 0xFFFFFFFFFFFFFFFF
                if h not in BY_HASH:
                    raise ValueError(f"allow_observed: unknown native hash 0x{h:016X}")
            else:
                for sub in item:
                    take(sub)
                return
            ns, nm, _sig, status = BY_HASH[h]
            if status != "observed":
                raise ValueError(f"allow_observed: {ns}.{nm} is {status!r}, not 'observed'")
            hashes.add(h)

        for item in natives:
            take(item)
        rt = _rt.current()
        before = len(rt.observed_grants.get(self.name, ()))
        total = rt.grant_observed(self.name, hashes)
        self._observed_granted = True
        if len(total) != before:
            self.log(f"observed natives allowed for this mod: {len(total)}")
        return len(total)

    # -- mod input (sdk/docs/input.md) ------------------------------------------------------------------------
    def action(self, name: str, default=None, key=None, bindings: str | None = None, analog: bool = False,
               label: str | None = None) -> Action:
        """A named input action "<mod>.<name>". ``default``: pad token(s) (``Pad.RB``); ``key``: key token(s)
        (``Key["2"]``); ``bindings``: the whole text instead (``"PAD_RB, KEY_2"``). ``analog``: value 0..1 from a
        trigger or stick. gta6mod_input.ini overrides the defaults, which are this mod's choice, not game facts."""
        text = bindings if bindings is not None else ", ".join(_tokens(default) + _tokens(key))
        full = f"{self.name}.{name}"
        aid = _input().register(full, 1 if analog else 0, text, label)
        a = Action(aid, full, analog)
        self._actions.append(a)
        return a

    def on_action(self, action: Action, on: str = "press", ms: int | None = None, repeat_ms: int | None = None,
                  max_ms: int | None = None):
        """Decorator: call ``fn`` when ``action`` fires: ``on="press"`` (default), ``"release"`` (``max_ms``: only
        after a press that short) or ``"hold"`` (held ``ms``; ``repeat_ms`` repeats). A plain function runs in the
        mod's input script on that tick (``action.value`` / ``held_ms`` read that frame); a generator runs as its
        own script, like a key handler."""
        def deco(fn: Callable) -> Callable:
            self._triggers.add(on, action.id, fn, max_ms if on == "release" else ms, repeat_ms)
            self._ensure_input()
            return fn
        return deco

    def claim(self, *actions, when=None) -> Claim:
        """While ``when`` holds (a ``Toggle``, a callable, a bool, or None = always), the actions' bound inputs are
        held back from the game (sdk/docs/input.md, "Claiming": needs LarpCity's input page; ``input.caps()``
        tells). Checked once per tick in the mod's input script; released when the mod stops."""
        flat: list[Action] = []
        for a in actions:
            flat += list(a) if isinstance(a, (list, tuple)) else [a]
        c = Claim(flat, when)
        self._claims.append(c)
        self._ensure_input()
        return c

    def menu(self, title: str, style=None):
        """A game-style menu drawn by the game (``gta6mod.menu.Menu``, keys F4 / RB + D-pad left by default). Its
        keys are given back and its actions unregistered when the mod stops. Call ``menu.begin()`` ... ``end()``
        from a ``loop`` (sdk/docs/draw_python_luau.md)."""
        from ..menu import Menu
        mu = Menu(title, style)
        self._stop.append(mu.release)
        return mu

    def inject(self, state: PadState | None = None, **values) -> bool:
        """Pad input the game sees this tick and the next (renew it every tick): ``inject(buttons=PadBit.A,
        rt=0.5)`` or a ``PadState``; ``inject(None)`` with no values ends it. False when the host cannot inject."""
        if state is None and values:
            state = PadState(**values)
        self._injecting = state is not None
        return _input().inject(self.name, state)

    def modal(self, active: bool = True) -> bool:
        """Take (True) or give back (False) the input modal for this mod (sdk/docs/input.md, "Modal"): while it is
        held, every other mod's actions read released and their claims and injections are suspended; this mod's own
        actions ("<name>.*") keep working. For menus. Given back when the mod stops. False when the runtime has no
        modal (input ABI 1.0) or refuses the call."""
        inp = _input()
        if not getattr(inp, "has_modal", False):
            return False
        ok = inp.modal(self.name, bool(active))
        if ok:
            self._modal = bool(active)
        return ok

    def host_keymap(self, active: bool = True) -> bool:
        """Ask the host to stop (True) or resume (False) turning keys into pad input itself, for a mod that does it
        with ``inject`` (sdk/docs/input.md, "Host keymap"). Given back when the mod stops. False when the runtime has no
        such call (input ABI before 1.2) or refuses it; check ``input.caps() & CAP_HOST_KEYMAP`` before injecting
        keys, or the host maps them a second time."""
        inp = _input()
        if not getattr(inp, "has_host_keymap", False):
            return False
        ok = inp.host_keymap(self.name, bool(active))
        if ok:
            self._keymap = bool(active)
        return ok

    # -- drivetrain (sdk/docs/vehicle.md) ------------------------------------------------------------------------
    def drivetrain(self, lapse_ms: int = 0):
        """A hold on the drivetrain of the vehicle the player drives (``gta6mod.vehicle.Hold``): targets set through
        it stay until ``release()`` (refreshed every tick by the script layer) and are released by ``stop()``.
        ``lapse_ms``: how long the runtime keeps a target after a missed refresh (0 = its default, 250 ms)."""
        from .. import vehicle as _v
        reg = _v.holds(self._sched)
        h = _v.Hold(reg, lapse_ms=lapse_ms, owner=self)
        self._holds.append(h)
        return h

    def _bind(self, kind: str, key, pad: int, mods, fn: Callable, ms: int | None = None,
              repeat_ms: int | None = None) -> Hotkey:
        b = self._hotkeys.add(kind, key, fn, pad, mods, ms, repeat_ms)
        self._ensure_input()
        return b

    def _ensure_input(self) -> None:
        if not self._input_registered:
            self._input_registered = True
            self._add("input", self._input_loop)

    @staticmethod
    def _read(query: str, action: int, pad: int) -> bool:
        return getattr(controls, query)(action, pad)

    @staticmethod
    def _read_action(aid: int):
        s = _input().state(aid)
        return s.pressed, s.just_pressed, s.just_released, s.held_ms

    def _input_loop(self):
        """Poll every binding each frame, then apply the blocks. A handler that waits runs as its own script
        (``<mod>.keyN``), so it never delays other bindings; a binding whose handler still runs does not fire."""
        while True:
            for b in self._hotkeys.poll(self._read, now()):
                g = _run(b.fn)
                if g is not None:
                    self._spawn_handler(b, g)
            for c in self._claims:
                on = c.active()
                if on != c.on:
                    c.on = on
                    for a in c.actions:
                        _input().claim(a.id, on)
            for t in self._triggers.poll(self._read_action, now()) if self._triggers.triggers else ():
                g = _run(t.fn)
                if g is not None:
                    self._spawn_handler(t, g)
            for blk in self._blocks:
                if blk.active():
                    for a in blk.actions:
                        controls.disable(a, blk.pad)
            self._purge_finished()
            yield wait(0)

    def _spawn_handler(self, b: Hotkey, gen) -> None:
        b.busy = True

        def runner():
            try:
                yield from gen
            finally:
                b.busy = False
        self._key_seq += 1
        self._add(f"key{self._key_seq}", runner)
        self._key_scripts.add(self._scripts[-1])

    def _purge_finished(self) -> None:
        done = {s.name for s in self._sched.scripts if s.done and s.name in self._key_scripts}
        for name in done:
            self._sched.remove(name)
            self._scripts.remove(name)
            self._key_scripts.discard(name)

    # -- shutdown ---------------------------------------------------------------
    def stop(self) -> list[BaseException]:
        """Stop the mod: cancel its scripts first (closing suspended handlers, which runs their ``finally``
        blocks), then turn every toggle off and run ``on_stop`` handlers. Each cleanup callback runs even
        if an earlier one fails; failures are logged and returned."""
        if self.stopped:
            return []
        self.stopped = True
        mine = set(self._scripts)
        for s in self._sched.scripts:
            if s.name in mine and not s.done:
                s.done = True
                if s.gen is not None:
                    try:
                        s.gen.close()
                    except ValueError:  # stop() was called from this script: it ends at its next yield
                        pass
        for name in self._scripts:
            self._sched.remove(name)
        self._scripts.clear()

        errors: list[BaseException] = []

        def guarded(fn: Callable[[], None]) -> None:
            try:
                fn()
            except Exception as e:  # noqa: BLE001 - every cleanup must get its turn
                errors.append(e)
                self.error(f"stop: cleanup failed: {e!r}")

        for c in self._claims:
            if c.on:
                c.on = False
                for a in c.actions:
                    guarded(lambda a=a: _input().claim(a.id, False))
        if self._injecting:
            self._injecting = False
            guarded(lambda: _input().inject(self.name, None))
        if self._modal:
            self._modal = False
            guarded(lambda: _input().modal(self.name, False))
        if self._keymap:
            self._keymap = False
            guarded(lambda: _input().host_keymap(self.name, False))
        for h in self._holds:
            if h.active:
                guarded(h.release)
        for a in self._actions:
            guarded(lambda a=a: _input().unregister(a.id))
        for t in self._toggles:
            if t.on:
                t.on = False
                for fn in t._disable:
                    guarded(fn)
        for fn in self._stop:
            guarded(fn)
        if self._observed_granted:  # after the cleanup, which may still need the granted natives
            self._observed_granted = False
            guarded(lambda: _rt.current().revoke_observed(self.name))
        return errors

