"""gta6mod.datastore: mod values under the game's ``ScriptDatastoreRoot`` (G-121), for UI rows to bind.

    from gta6mod import datastore

    hud = datastore.container("myModHud")          # ScriptDatastoreRoot.myModHud
    speed = hud.add_float("speed", 0.0)            # ScriptDatastoreRoot.myModHud.speed
    shown = hud.add_bool("visible", True)
    speed.set(42.5)                                # _DATABINDING_WRITE_DATA_FLOAT
    hud.remove()                                   # _DATABINDING_REMOVE_DATA_ENTRY (also done at the mod's stop)

A UI row (``gta6mod.ui_content`` override) binds them with ``PATH_ABSOLUTE ScriptDatastoreRoot.myModHud.speed``, as
the shipped HUD binds ``ScriptDatastoreRoot.wantedInfo.wantedLevel`` (findings/phase5/35 §6.2).

What is read in the game (build 1.0.2.1, static; findings/phase5/37 §G-121, 43_ui_feedback_and_providers.md):

* Keys are the **case-sensitive** joaat of each path segment (``key("wantedInfo")`` = ``0xF790A7D4``); the
  natives' ``Hash`` slots would lower-case a ``str``, so this module always passes the number.
* ``container(name)`` is ``_DATABINDING_ADD_DATA_CONTAINER_FROM_PATH_BY_HASH(0, key)``: path 0 is the store's
  default parent, as the game's own ``scriptbase`` passes it for ``wantedInfo``. Nested containers use
  ``_DATABINDING_ADD_DATA_CONTAINER_BY_HASH(parent, key)``.
* Values: int, float, bool only (no text, list or string adder exists in this native family).
* Every add returns 0 while the game's script datastore is not open (``[0x149e24980]`` null; who opens it is not
  established). This module raises ``DatastoreError`` then, and adds nothing.

Assumptions (not established; G-121 live checks): that a second add of an existing key is harmless (this module
never makes one: it caches every entry by (parent, key) and returns the cached one), that entries outlive the
adding script (they belong to the root node, not to a script thread), and that the UI picks up a container added
after the screen bound its path. The natives are ``observed``: real backends need ``allow_unverified``.

Natives: call from a script tick (or ``ui.defer``), never from a frame function.
"""
from __future__ import annotations

from typing import Union

from . import script as _script
from .joaat import joaat_raw

__all__ = ["DatastoreError", "Container", "Entry", "key", "container", "ROOT_NAME", "ROOT_KEY"]

ROOT_NAME = "ScriptDatastoreRoot"
ROOT_KEY = 0x89143C81  # case-sensitive joaat("ScriptDatastoreRoot"), the immediate in the root's init 0x145bd0230

_U32 = 0xFFFFFFFF


class DatastoreError(RuntimeError):
    """An add returned 0 (the script datastore is not open, or the game refused the key), or a removed entry was used."""


def key(name: Union[str, int]) -> int:
    """Case-sensitive joaat of one path segment (``key("playerInfo")`` = ``0x87697C48``); an int is taken as is."""
    if isinstance(name, bool):
        raise TypeError("a datastore key is a str or an int")
    if isinstance(name, int):
        return name & _U32
    if not isinstance(name, str) or not name or "." in name:
        raise ValueError(f"a datastore key is one non-empty path segment without '.', got {name!r}")
    return joaat_raw(name.encode("utf-8"))


def _natives():
    from . import natives as N  # noqa: N812 - imported here: the bindings module is large
    return N.DATABINDING


def _id(ret: int, what: str) -> int:
    i = int(ret) & _U32
    if i == 0:
        raise DatastoreError(f"{what} returned 0: the game's script datastore is not open, or the add was refused")
    return i


class Entry:
    """One value under a container. ``kind`` is ``"int"``, ``"float"`` or ``"bool"``; ``value`` is the last value
    this mod wrote (the module does not read the game back)."""

    def __init__(self, parent: "Container", name: str, kid: int, entry_id: int, kind: str, value) -> None:
        self.parent, self.name, self.key, self.id, self.kind, self.value = parent, name, kid, entry_id, kind, value

    @property
    def path(self) -> str:
        return f"{self.parent.path}.{self.name}"

    def set(self, value) -> None:
        if self.parent.removed:
            raise DatastoreError(f"{self.path}: its container was removed")
        D = _natives()  # noqa: N806
        if self.kind == "int":
            v = _int(value)
            D._DATABINDING_WRITE_DATA_INT(self.id, v)
        elif self.kind == "float":
            v = float(value)
            D._DATABINDING_WRITE_DATA_FLOAT(self.id, v)
        else:
            v = bool(value)
            D._DATABINDING_WRITE_DATA_BOOL(self.id, v)
        self.value = v

    def __repr__(self) -> str:
        return f"Entry({self.path}={self.value!r}, {self.kind}, id {self.id:#x})"


def _int(value) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise TypeError(f"an int entry takes an int, got {type(value).__name__}")
    if not -0x80000000 <= value <= _U32:
        raise ValueError(f"an int entry holds 32 bits, got {value}")
    return value - 0x100000000 if value > 0x7FFFFFFF else value


class Container:
    """A container under ``ScriptDatastoreRoot`` (or under another container). Adds are cached by key."""

    def __init__(self, name: str, kid: int, entry_id: int, parent: "Container | None") -> None:
        self.name, self.key, self.id, self.parent = name, kid, entry_id, parent
        self.removed = False
        self._children: dict[int, Union["Container", Entry]] = {}
        self._registry: dict[int, "Container"] | None = None  # the mod's top-level table (top-level containers)

    @property
    def path(self) -> str:
        return f"{self.parent.path if self.parent else ROOT_NAME}.{self.name}"

    def _live(self) -> None:
        if self.removed:
            raise DatastoreError(f"{self.path} was removed")

    def _cached(self, kid: int, cls: type, kind: str | None = None):
        have = self._children.get(kid)
        if have is None:
            return None
        if not isinstance(have, cls) or (kind is not None and have.kind != kind):
            raise DatastoreError(f"{self.path}: key {kid:#010x} is already a {getattr(have, 'kind', 'container')}")
        return have

    def container(self, name: Union[str, int]) -> "Container":
        self._live()
        kid = key(name)
        have = self._cached(kid, Container)
        if have is not None:
            return have
        cid = _id(_natives()._DATABINDING_ADD_DATA_CONTAINER_BY_HASH(self.id, kid), f"{self.path}: add container")
        c = Container(_label(name), kid, cid, self)
        self._children[kid] = c
        return c

    def _add(self, name, kind: str, value) -> Entry:
        self._live()
        kid = key(name)
        have = self._cached(kid, Entry, kind)
        if have is not None:
            return have
        D = _natives()  # noqa: N806
        if kind == "int":
            v = _int(value)
            ret = D._DATABINDING_ADD_DATA_INT_BY_HASH(self.id, kid, v)
        elif kind == "float":
            v = float(value)
            ret = D._DATABINDING_ADD_DATA_FLOAT_BY_HASH(self.id, kid, v)
        else:
            v = bool(value)
            ret = D._DATABINDING_ADD_DATA_BOOL_BY_HASH(self.id, kid, v)
        e = Entry(self, _label(name), kid, _id(ret, f"{self.path}: add {kind}"), kind, v)
        self._children[kid] = e
        return e

    def add_int(self, name: Union[str, int], value: int = 0) -> Entry:
        return self._add(name, "int", value)

    def add_float(self, name: Union[str, int], value: float = 0.0) -> Entry:
        return self._add(name, "float", value)

    def add_bool(self, name: Union[str, int], value: bool = False) -> Entry:
        return self._add(name, "bool", value)

    def remove(self) -> None:
        """``_DATABINDING_REMOVE_DATA_ENTRY(id)`` for this container (its children go with it in the game's tree
        [assumption]); a second call does nothing."""
        if self.removed:
            return
        self.removed = True
        _mark_removed(self)
        if self.parent is None:
            if self._registry is not None:
                self._registry.pop(self.key, None)
        else:
            self.parent._children.pop(self.key, None)
        _natives()._DATABINDING_REMOVE_DATA_ENTRY(self.id)

    def __repr__(self) -> str:
        return f"Container({self.path}, id {self.id:#x}{', removed' if self.removed else ''})"


def _mark_removed(c: Container) -> None:
    for ch in c._children.values():
        if isinstance(ch, Container):
            ch.removed = True
            _mark_removed(ch)


def _label(name: Union[str, int]) -> str:
    return name if isinstance(name, str) else f"0x{name & _U32:08X}"


# top-level containers per scheduler (a mod's), removed at that scheduler's stop event
_roots: dict[int, dict[int, Container]] = {}


def container(name: Union[str, int]) -> Container:
    """``ScriptDatastoreRoot.<name>``: added on first use, then cached for this mod; removed at the mod's stop."""
    sched = _script.scheduler()
    sk = id(sched)
    roots = _roots.get(sk)
    if roots is None:
        roots = _roots[sk] = {}

        def _stop() -> None:
            for c in list(_roots.pop(sk, {}).values()):
                c.remove()
        sched.on_stop(_stop)
    kid = key(name)
    have = roots.get(kid)
    if have is not None:
        return have
    cid = _id(_natives()._DATABINDING_ADD_DATA_CONTAINER_FROM_PATH_BY_HASH(None, kid),
              f"{ROOT_NAME}.{_label(name)}: add container")
    c = roots[kid] = Container(_label(name), kid, cid, None)
    c._registry = roots
    return c
