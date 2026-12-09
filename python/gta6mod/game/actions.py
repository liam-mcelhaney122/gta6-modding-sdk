"""When ``Mod.on_action`` handlers fire (twin of ``sdk/luau/lib/actions.luau``). Pure logic: ``Triggers.poll(read,
now)`` reads each action through ``read(id) -> (pressed, just_pressed, just_released, held_ms)`` and returns the
triggers that fire this tick. The input layer computes the action states once per tick (sdk/docs/input.md), so every
trigger of every mod sees the same frame.

- **press** fires on the tick the action is just pressed.
- **release** fires on the tick it is just released; with ``max_ms`` only when that press lasted at most ``max_ms``.
- **hold** fires once the action has been held ``ms``, then ``repeat_ms`` after each fire while still held (once
  without ``repeat_ms``).
- A trigger with ``busy`` set does not fire; a hold's count still advances.
- A gated input (game window in the background, overlay menu open, runtime stopping) reads as a release.
"""
from __future__ import annotations

import math
from typing import Callable

PRESS, RELEASE, HOLD = "press", "release", "hold"

Reader = Callable[[int], tuple[bool, bool, bool, int]]


class Trigger:
    __slots__ = ("kind", "id", "ms", "repeat_ms", "fn", "busy", "next_at")

    def __init__(self, kind: str, aid: int, fn, ms: int | None = None, repeat_ms: int | None = None):
        if kind not in (PRESS, RELEASE, HOLD):
            raise ValueError(f"unknown trigger kind {kind!r}")
        if kind == HOLD and (ms is None or ms < 0):
            raise ValueError("a hold trigger needs ms >= 0")
        if ms is not None and ms < 0:
            raise ValueError("ms must be >= 0")
        if repeat_ms is not None and repeat_ms <= 0:
            raise ValueError("repeat_ms must be > 0")
        self.kind, self.id, self.fn, self.ms, self.repeat_ms = kind, aid, fn, ms, repeat_ms
        self.busy = False
        self.next_at: float | None = None


class Triggers:
    def __init__(self) -> None:
        self.triggers: list[Trigger] = []

    def add(self, kind: str, aid: int, fn, ms: int | None = None, repeat_ms: int | None = None) -> Trigger:
        t = Trigger(kind, aid, fn, ms, repeat_ms)
        self.triggers.append(t)
        return t

    def poll(self, read: Reader, now: int) -> list[Trigger]:
        cache: dict[int, tuple[bool, bool, bool, int]] = {}
        fired: list[Trigger] = []
        for t in self.triggers:
            if t.id not in cache:
                cache[t.id] = read(t.id)
            pressed, just_pressed, just_released, held = cache[t.id]
            fire = False
            if t.kind == PRESS:
                fire = just_pressed
            elif t.kind == RELEASE:
                fire = just_released and (t.ms is None or held <= t.ms)
            elif not pressed:
                t.next_at = None
            else:
                if just_pressed or t.next_at is None:
                    t.next_at = t.ms
                if t.next_at is not None and held >= t.next_at:
                    fire = True
                    t.next_at = held + t.repeat_ms if t.repeat_ms else math.inf
            if fire and not t.busy:
                fired.append(t)
        return fired
