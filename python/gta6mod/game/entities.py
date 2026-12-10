"""Entity, Ped and Vehicle wrappers, and model streaming.

A wrapper holds the 16-byte script handle exactly as a native returned it (a Python int). It never builds
or changes a handle. A handle whose low 8 bytes are 0 means "no entity", and such a wrapper is falsy.
"""
from __future__ import annotations

import math
from typing import Generator

from ..model_key import as_model_key
from ..types import Vector3
from . import names as n
from .core import hash_of, now, wait

MASK64 = 0xFFFFFFFFFFFFFFFF

#: Driver seat for SET_PED_INTO_VEHICLE. Static evidence (findings/phase5/30_script_layer_evidence.md, G-083):
#: the handler maps seat s >= -1 to internal seat s + 1 (-2 = any free seat), and story scripts pass -1 at 197
#: of the 203 sites that seat the player ped. Not yet confirmed in game.
SEAT_DRIVER = -1


def _vec(v) -> Vector3:
    return v if isinstance(v, Vector3) else Vector3(*v)


class Entity:
    """Any script entity. Reads are properties; writes are property setters or ``set_*`` methods."""

    __slots__ = ("handle",)

    def __init__(self, handle: int):
        self.handle = int(handle)

    def __bool__(self) -> bool:
        return (self.handle & MASK64) != 0

    def __eq__(self, other) -> bool:
        return isinstance(other, Entity) and other.handle == self.handle

    def __hash__(self) -> int:
        return hash(self.handle)

    def __repr__(self) -> str:
        return f"{type(self).__name__}(0x{self.handle:x})"

    # -- state ------------------------------------------------------------------
    @property
    def exists(self) -> bool:
        return bool(self) and n.entity.does_exist(self.handle)

    @property
    def position(self) -> Vector3:
        return n.entity.get_coords(self.handle, True, False)

    @position.setter
    def position(self, pos) -> None:
        p = _vec(pos)
        n.entity.set_coords(self.handle, p, False, False, False, False)

    @property
    def heading(self) -> float:
        return n.entity.get_heading(self.handle)

    @heading.setter
    def heading(self, degrees: float) -> None:
        n.entity.set_heading(self.handle, float(degrees))

    @property
    def health(self) -> int:
        return n.entity.get_health(self.handle)

    @health.setter
    def health(self, value: int) -> None:
        n.entity.set_health(self.handle, int(value), 0, 0, 0)  # killer: no entity

    @property
    def max_health(self) -> int:
        return n.entity.get_max_health(self.handle, False)

    @property
    def is_dead(self) -> bool:
        return n.entity.is_dead(self.handle)

    @property
    def speed(self) -> float:
        return n.entity.get_speed(self.handle)

    @property
    def forward(self) -> Vector3:
        return n.entity.get_forward_vector(self.handle)

    @property
    def model(self) -> int:
        """GET_ENTITY_MODEL: the 64-bit model key (the handler returns the qword at model info +0x60, G-131); compare
        it with ``models.hash_of(name)``. 0 when the entity has none."""
        return n.entity.get_model(self.handle)

    @property
    def visible(self) -> bool:
        return n.entity.is_visible(self.handle)

    @visible.setter
    def visible(self, on: bool) -> None:
        n.entity.set_visible(self.handle, bool(on))

    # -- actions ----------------------------------------------------------------
    def set_invincible(self, on: bool = True) -> None:
        n.entity.set_invincible(self.handle, bool(on))

    def freeze(self, on: bool = True) -> None:
        n.entity.freeze_position(self.handle, bool(on))

    def set_velocity(self, v) -> None:
        v = _vec(v)
        n.entity.set_velocity(self.handle, v)

    def heal(self) -> None:
        """Set health to max health."""
        self.health = self.max_health

    def offset(self, x: float = 0.0, y: float = 0.0, z: float = 0.0) -> Vector3:
        """World position of a point given in this entity's local frame (x right, y forward, z up)."""
        return n.entity.get_offset_from_entity_in_world_coords(self.handle, Vector3(float(x), float(y), float(z)))

    def distance_to(self, other) -> float:
        a = self.position
        b = other.position if isinstance(other, Entity) else _vec(other)
        return math.dist((a.x, a.y, a.z), (b.x, b.y, b.z))

    # -- lifetime ---------------------------------------------------------------
    def delete(self) -> None:
        """Delete the entity (DELETE_ENTITY). The native takes the handle by pointer and clears it, so this
        wrapper's handle becomes what the game wrote back: 0 (falsy) once it is gone. The game only deletes
        entities this script created; it clears the handle either way."""
        (self.handle,) = n.entity.delete(self.handle)

    def release(self) -> None:
        """Tell the game this script no longer needs the entity (SET_ENTITY_AS_NO_LONGER_NEEDED); the world may
        clean it up later. The game clears the handle (the wrapper turns falsy) only when it accepted it."""
        (self.handle,) = n.entity.set_as_no_longer_needed(self.handle)

    # -- decorators -------------------------------------------------------------
    def decor_set_string(self, name, value) -> bool:
        """DECOR_SET_STRING: store the 32-bit ``value`` under the decorator ``name`` on this entity; both are
        hashed with ``hash_of`` (a name or an int). Returns the native's BOOL.

        Evidence: ``propertyName`` is a key compared in the entity's decorator list (compare rule,
        findings/phase5/34); ``value`` is a hash the scripts pass through their hashed-name wrapper (39 of 50
        sites, findings/phase5/38 §2.2) and the handler stores it at decorator entry +0x18 only after checking
        that entry's type is 4 (``0x14267ea86``). So the decorator has to exist with that type; which
        ``decor.register`` type value makes it so is not established. Unverified live; the native is
        ``observed`` (real backends need ``allow_unverified``).
        """
        return n.decorator.decor_set_string(self.handle, hash_of(name), hash_of(value))


class Ped(Entity):
    __slots__ = ()

    def set_can_ragdoll(self, on: bool) -> None:
        n.ped.set_can_ragdoll(self.handle, bool(on))

    def in_vehicle(self) -> bool:
        return n.ped.is_in_any_vehicle(self.handle, False, 0, 0)

    def vehicle(self) -> "Vehicle | None":
        """The vehicle this ped is in, or None."""
        if not self.in_vehicle():
            return None
        v = Vehicle(n.ped.get_vehicle_ped_is_using(self.handle, 0))
        return v if v else None

    def put_into(self, vehicle: "Vehicle", seat: int = SEAT_DRIVER) -> None:
        n.ped.set_into_vehicle(self.handle, vehicle.handle, int(seat))

    def set_blackboard_hash(self, variable, value, remove_timer: int) -> None:
        """_SET_PED_BLACKBOARD_HASH: set the ped blackboard variable ``variable`` to the hash ``value`` (both a
        name or an int, see ``hash_of``). ``remove_timer`` is passed unchanged as the native's int; its unit and
        special values are not established.

        Evidence: the handler is the same code as _SET_PED_BLACKBOARD_INT (core ``0x144be2090``) with the
        variable key tagged by bit 33 (``0x144be20ea``); ``variableName`` is compare-proven (findings/phase5/34),
        ``value`` is a hash by script evidence (203 wrapped constants, findings/phase5/38 §2.2). Whether
        _GET_PED_BLACKBOARD_HASH reads back what this writes is not established (its tag was not decoded,
        findings/phase5/36 §3), so there is no getter helper. Unverified live.
        """
        n.ped.set_blackboard_hash(self.handle, hash_of(variable), hash_of(value), int(remove_timer))

    def task_react(self, reacting_to: "Entity | None", coords, reaction, p6: float, p7: float, p8: int) -> None:
        """TASK_REACT: give this ped the react task toward ``reacting_to`` (an entity, or None for a null
        handle) at ``coords``, with the reaction ``reaction`` (a name or an int, see ``hash_of``).

        Evidence: the handler builds a task object (vtable ``0x1464089a0``) and copies the reaction key into it
        (``0x141392990``, task +0x120; findings/phase5/36 §3); the key is a hash by script evidence: 204
        constants at the slot, 31 of 36 distinct ones also passed to TASK_COWER and the ped emotional-preset
        natives (findings/phase5/38 §2.2). ``p6``, ``p7`` (floats) and ``p8`` (int) are passed unchanged; their
        meaning is unknown, as are the reactions the game accepts. Unverified live.
        """
        target = reacting_to.handle if reacting_to is not None else 0
        n.task.react(self.handle, target, _vec(coords), hash_of(reaction), float(p6), float(p7), int(p8))


class Vehicle(Entity):
    __slots__ = ()

    def repair(self) -> None:
        n.vehicle.set_fixed(self.handle)

    @property
    def drivetrain(self):
        """The script layer's hold on this vehicle's drivetrain (``gta6mod.vehicle.Hold``), the same object on every
        access. Reads and targets apply only while the player drives this vehicle (checked with a native on each
        refresh); otherwise ``read()`` returns None and setters return False. sdk/docs/vehicle.md."""
        from .. import vehicle as _v
        reg = _v.holds()
        return reg.get(("vehicle", self.handle), lambda: _v.Hold(reg, handle=self.handle))

    @staticmethod
    def spawn(model, position, heading: float = 0.0,
              timeout_ms: int = 2000) -> Generator[object, None, "Vehicle | None"]:
        """Stream the model, create the vehicle, release the model. ``veh = yield from Vehicle.spawn(...)``.

        Returns None when the model does not load in time or the game refuses to create the vehicle.
        """
        h = models.hash_of(model)
        if not (yield from models.request(h, timeout_ms)):
            return None
        p = _vec(position)
        # CREATE_VEHICLE is still the GTA V seed hash (no 1.0.2.1 handler; the game's creator A721084C169B6AD6 is
        # Task-based and not wrapped, G-082). Its seed slot is a 32-bit Hash, so it gets the key's low 32 bits.
        veh = Vehicle(n.vehicle.create(h & 0xFFFFFFFF, p.x, p.y, p.z, float(heading), False, False, False))
        models.release(h)
        return veh if veh else None


class _Decor:
    """Entity decorators (the per-entity values are ``Entity.decor_set_string``)."""

    def register(self, name, decor_type: int) -> None:
        """DECOR_REGISTER: register the decorator ``name`` (a name or an int, see ``hash_of``) with the int
        ``decor_type``, passed unchanged. ``propertyName`` is compare-proven: a chained hash map keyed by it
        (``0x14267f000``, findings/phase5/34). The meaning of the type values in GTA VI is not established;
        DECOR_SET_STRING stores only into an entry of type 4 (findings/phase5/38 §2.2). Unverified live."""
        n.decorator.decor_register(hash_of(name), int(decor_type))


decor = _Decor()


class _Models:
    """Model streaming. A model is a name or its 64-bit GTA VI model key (G-131, ``gta6mod.model_key``): the
    MurmurHash3 h1 of the lower-cased name, not GTA V's 32-bit joaat. REQUEST_MODEL, HAS_MODEL_LOADED,
    IS_MODEL_VALID and SET_MODEL_AS_NO_LONGER_NEEDED (the observed hashes) compare the full qword
    (re-db script-vm.model_keys.json)."""

    @staticmethod
    def hash_of(model) -> int:
        """The 64-bit model key of a name, or an int key unchanged (a negative int as its two's complement); an
        int outside the 64-bit range is an error, never cut."""
        return as_model_key(model)

    key = hash_of

    def is_valid(self, model) -> bool:
        return n.streaming.is_model_valid(self.hash_of(model))

    def request(self, model, timeout_ms: int = 2000) -> Generator[object, None, bool]:
        """Request a model and wait until it is loaded. ``ok = yield from models.request("enduro")``."""
        h = self.hash_of(model)
        n.streaming.request_model(h, False)
        loaded = False
        try:
            deadline = now() + timeout_ms
            while not n.streaming.has_model_loaded(h):
                if now() > deadline:
                    return False
                yield wait(0)
            loaded = True
            return True
        finally:
            if not loaded:  # timed out, or the script was cancelled (Mod.stop closes the generator)
                self.release(h)

    def release(self, model) -> None:
        n.streaming.set_model_as_no_longer_needed(self.hash_of(model))


models = _Models()
