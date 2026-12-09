"""Map blips (ui.blip) over the hash-named MAP natives whose slots were read in the 1.0.2.1 handlers.

    from gta6mod.game import blip
    b = blip.Blip.for_coords(style_hash, (x, y, z))    # None when the game made no blip
    b.position = next_checkpoint                       # SET_BLIP_COORDS
    b.set_sprite(sprite_hash)
    b.remove()                                         # REMOVE_BLIP; b.id becomes 0

A blip is a 32-bit id (slot 0 of every MAP native here is read as 32 bits). Read in the handlers (static RE,
sdk/docs/race.md): BLIP_ADD_FOR_COORDS (style hash, packed coord) -> id; SET_BLIP_SPRITE (id, hash, bool slot 2);
BLIP_ADD_MODIFIER (id, hash) -> bool; DOES_BLIP_EXIST (id) -> bool; GET_BLIP_COORDS / SET_BLIP_COORDS (id[, packed
coord]); REMOVE_BLIP (handler 0x1444c2080 -> 0x145e53300) reads the id **through a pointer** (0x145e53335) and writes
0 back (0x145e53355) when its remove call succeeds: the in/out int code ``J``.

**Missing, so not wrapped:**

* style and sprite hashes: which values the game's race scripts pass was not read, so there are no named styles.
* BLIP_ADD_FOR_ENTITY: slots 3-7 (two 32-bit values, a 16-byte block, a bool) are not known.

Every native here is ``observed``: a real backend refuses it unless the runtime allows unverified natives or the
mod opted in (``Mod.allow_observed(blip.NATIVES)``). None of this has run in game (gap G-132).
"""
from __future__ import annotations

from ..types import Vector3
from . import names as n
from .core import hash_of

#: The natives this module calls (for ``Mod.allow_observed``).
NATIVES = (
    "MAP.BLIP_ADD_FOR_COORDS",
    "MAP.SET_BLIP_SPRITE",
    "MAP.BLIP_ADD_MODIFIER",
    "MAP.DOES_BLIP_EXIST",
    "MAP.GET_BLIP_COORDS",
    "MAP.SET_BLIP_COORDS",
    "MAP.REMOVE_BLIP",
)


def _vec(v) -> Vector3:
    return v if isinstance(v, Vector3) else Vector3(*v)


class Blip:
    __slots__ = ("id",)

    def __init__(self, blip_id: int):
        self.id = int(blip_id)

    def __repr__(self) -> str:
        return f"Blip({self.id})"

    def __bool__(self) -> bool:
        return self.id != 0

    @classmethod
    def for_coords(cls, style, pos) -> "Blip | None":
        """BLIP_ADD_FOR_COORDS: a blip of ``style`` (a hash, or a name joaat-ed lower-case) at ``pos``; None when
        the game returned 0."""
        bid = n.map.blip_add_for_coords(hash_of(style), _vec(pos))
        return cls(bid) if bid else None

    @property
    def exists(self) -> bool:
        return bool(self) and n.map.does_blip_exist(self.id)

    @property
    def position(self) -> Vector3:
        return n.map.get_blip_coords(self.id)

    @position.setter
    def position(self, pos) -> None:
        n.map.set_blip_coords(self.id, _vec(pos))

    def set_sprite(self, sprite, p2: bool = False) -> None:
        """SET_BLIP_SPRITE: sprite hash (or name); ``p2`` is the handler's bool slot 2, meaning unknown."""
        n.map.set_blip_sprite(self.id, hash_of(sprite), bool(p2))

    def add_modifier(self, modifier) -> bool:
        return n.map.blip_add_modifier(self.id, hash_of(modifier))

    def remove(self) -> bool:
        """REMOVE_BLIP: remove this blip. The game takes the id through a pointer and writes 0 back when it removed
        the blip; ``id`` takes the value read back. True when it became 0. A blip that is already 0 is not passed."""
        if not self.id:
            return False
        (self.id,) = n.map.remove_blip(self.id)
        return self.id == 0
