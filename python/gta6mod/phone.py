"""Phone events over the UI-app reads (API 0.10; reference: sdk/docs/ui_apps.md, "Phone events").

    from gta6mod import phone

    @phone.on_change
    def changed(ev):
        if ev.kind == "opened":   log(f"phone opened on {ev.screen_name or hex(ev.screen)}")
        elif ev.kind == "screen": log(f"screen {hex(ev.previous)} -> {hex(ev.screen)}")
        elif ev.kind == "closed": log("phone closed")

    phone.is_open(); phone.screen(); phone.screen_name()

"Open" is the game's own test (``IsActive`` of app ``cellphone``, as 0x1423bf890 / 0x143d3c3a0 ask it). "Screen" is
the state on top of the phone app's flow stack: the phone's own id when nothing is pushed, ``PHONE_STATE_CAMERA``
for the camera; other values are candidates (``ui_apps.state_name``). Events come from polling once per script tick
(a short open-close between two ticks is not seen). A read that fails (``why`` other than OK / NOT_REGISTERED) keeps
the last known state, so a bad frame does not flap open/closed. Nothing here draws.

``Watcher`` is the same logic for manual polling: ``w = phone.Watcher(); for ev in w.poll(): ...``.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Callable

from . import script as _script
from . import ui_apps as _ua

_SCRIPT = "gta6mod.phone"


@dataclass(frozen=True)
class Event:
    kind: str            # "opened" | "closed" | "screen"
    screen: int          # the state now (for "closed": the last state seen while open)
    previous: int        # the state before (0 for "opened")
    at_ms: int           # game time of the poll that saw it

    @property
    def screen_name(self) -> str | None:
        return _ua.state_name(self.screen)


class Watcher:
    """Turns successive reads of one app (default: the phone) into events. ``poll()`` reads once."""

    def __init__(self, app: int | str = _ua.APP_CELLPHONE) -> None:
        self.app = _ua.hash_of(app)
        self.open = False
        self.screen = 0
        self._seen = False

    def feed(self, info: _ua.AppInfo, now_ms: int = 0) -> list[Event]:
        """One read in, the events it implies out (pure: the tests drive it directly)."""
        if info.why not in (_ua.Why.OK, _ua.Why.NOT_REGISTERED):
            return []                       # unreadable this time: keep the last state
        is_open = bool(info.active)
        screen = info.state if is_open else 0
        out: list[Event] = []
        if is_open and not self.open:
            out.append(Event("opened", screen, 0, now_ms))
        elif not is_open and self.open and self._seen:
            out.append(Event("closed", self.screen, self.screen, now_ms))
        elif is_open and screen != self.screen:
            out.append(Event("screen", screen, self.screen, now_ms))
        self.open, self._seen = is_open, True
        if is_open:
            self.screen = screen
        return out

    def poll(self) -> list[Event]:
        from . import runtime as _rt
        return self.feed(_ua.info(self.app), _rt.current().now_ms())


_handlers: dict[int, list[Callable[[Event], object]]] = {}   # id(scheduler) -> handlers
_watchers: dict[int, Watcher] = {}


def _tick(sched: _script.Scheduler) -> None:
    w = _watchers[id(sched)]
    for ev in w.poll():
        for fn in list(_handlers.get(id(sched), [])):
            fn(ev)


def on_change(fn: Callable[[Event], object] | None = None):
    """Register ``fn(ev)`` for phone events on the current scheduler (a decorator, or a call). The poll runs as the
    script ``gta6mod.phone``; the scheduler's stop event removes it."""
    def deco(f):
        sched = _script.scheduler()
        key = id(sched)
        if key not in _watchers:
            _watchers[key] = Watcher()
            _handlers[key] = []
            sched.add(_SCRIPT, lambda: _tick(sched))

            def forget(k=key):
                _watchers.pop(k, None)
                _handlers.pop(k, None)
            sched.on_stop(forget)
        _handlers[key].append(f)
        return f
    return deco(fn) if fn is not None else deco


def is_open() -> bool:
    return _ua.is_active(_ua.APP_CELLPHONE)


def screen() -> int:
    """The phone's state hash while it is open, else 0."""
    i = _ua.info(_ua.APP_CELLPHONE)
    return i.state if i.active else 0


def screen_name() -> str | None:
    return _ua.state_name(screen())
