"""The script entity registry: the GTA VI way story scripts get their peds, vehicles, props, pickups, trains,
volumes and scenario points (findings/phase5/32_native_naming.md, G-030).

    from gta6mod.game import registry
    ped = registry.ped(some_id)          # Ped, or None when the id resolves to nothing of that type

Each lookup is one _GET_REGISTERED_* native (named at high confidence from its handler chain): a 32-bit id is
resolved in the running script's scope to a registry member, and a typed builder returns that member's
16-byte handle only when the member has the requested type tag (``joaat`` of ``ped``, ``vehicle``, ``prop``,
``pickup``, ``weaponpickup``, ``train``); otherwise a null handle.

What the id is, is not established: a 32-bit value the scripts mostly pass as constants, none of which is
the joaat of a known word, and who fills the registry is not traced. So these helpers take the id as an
``int`` only (a ``str`` is refused rather than hashed into a guess). A lookup from a script whose scope has
no such member returns None. All are ``observed`` natives (real backends need ``allow_unverified``) and
unverified live (G-002: one lookup with an id from a mission script).
"""
from __future__ import annotations

from . import names as n
from .entities import MASK64, Entity, Ped, Vehicle


def _id(value) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise TypeError(f"registry id must be an int, got {type(value).__name__}")
    return value & 0xFFFFFFFF


def _non_null(handle: int) -> bool:
    return (handle & MASK64) != 0


class _Registry:
    def ped(self, id: int) -> Ped | None:  # noqa: A002 - the native's parameter name
        """_GET_REGISTERED_PED: a member tagged ``ped``, or the ped of a member tagged ``perschar``."""
        p = Ped(n.unknown.get_registered_ped(_id(id)))
        return p if p else None

    def vehicle(self, id: int) -> Vehicle | None:  # noqa: A002
        """_GET_REGISTERED_VEHICLE: a member tagged ``vehicle``."""
        v = Vehicle(n.unknown.get_registered_vehicle(_id(id)))
        return v if v else None

    def train(self, id: int) -> Vehicle | None:  # noqa: A002
        """_GET_REGISTERED_TRAIN: a member tagged ``train`` (its results go to Vehicle parameters)."""
        v = Vehicle(n.unknown.get_registered_train(_id(id)))
        return v if v else None

    def prop(self, id: int) -> Entity | None:  # noqa: A002
        """_GET_REGISTERED_PROP: a member tagged ``prop``."""
        e = Entity(n.unknown.get_registered_prop(_id(id)))
        return e if e else None

    def pickup(self, id: int) -> Entity | None:  # noqa: A002
        """_GET_REGISTERED_PICKUP: a member tagged ``pickup``."""
        e = Entity(n.unknown.get_registered_pickup(_id(id)))
        return e if e else None

    def weapon_pickup(self, id: int) -> Entity | None:  # noqa: A002
        """_GET_REGISTERED_WEAPON_PICKUP: a member tagged ``weaponpickup``."""
        e = Entity(n.unknown.get_registered_weapon_pickup(_id(id)))
        return e if e else None

    def perschar_ped(self, id: int) -> Ped | None:  # noqa: A002
        """_GET_REGISTERED_PERSCHAR_PED: the ped handle of the member's perschar store entry (+0x18)."""
        p = Ped(n.unknown.get_registered_perschar_ped(_id(id)))
        return p if p else None

    def perschar(self, id: int) -> int | None:  # noqa: A002
        """_GET_REGISTERED_PERSCHAR: the persistent-character handle of the member's perschar store entry (+0x8),
        as the 16-byte handle int the native returned (a PersChar is not an entity, so no wrapper), or None."""
        h = n.unknown.get_registered_perschar(_id(id))
        return h if _non_null(h) else None

    def volume(self, id: int) -> int | None:  # noqa: A002
        """_GET_REGISTERED_VOLUME: the 32-bit volume handle of the member's volume store entry (+0x4), or None
        when the game returns -1 (the store's value for no volume)."""
        v = n.unknown.get_registered_volume(_id(id))
        return None if v == -1 else v

    def scenario_point(self, id: int) -> int | None:  # noqa: A002
        """_GET_REGISTERED_SCENARIO_POINT: the member's 16-byte scenario-point handle (the ``h`` code, G-099), as
        an int to pass to scenario-point natives, or None when it is null."""
        h = n.unknown.get_registered_scenario_point(_id(id))
        return h if _non_null(h) else None


registry = _Registry()
