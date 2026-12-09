"""Waypoint recordings (route.recording): the game's streamed route polylines, by 32-bit hash.

    from gta6mod.game import route
    rec = route.Recording(0x298BC818)               # a hash, or a name (joaat-ed lower-case)
    if (yield from rec.load(5000)):
        pts = rec.points()                          # [Vector3, ...]
        i = rec.closest(pos)                        # nearest point index or None
        d = rec.distance_along(i)

Slot layouts are read from the 1.0.2.1 handlers (static RE; findings/races/01_race_natives.md, sdk/docs/race.md),
not taken from GTA V's nativedb:

* REQUEST / GET_IS_..._LOADED / REMOVE (``u``): slot 0 is the recording hash, compared as a 32-bit key.
* WAYPOINT_RECORDING_GET_NUM_POINTS (``uI>b``): writes 0, then the u16 point count when the recording is loaded;
  false when it is not.
* WAYPOINT_RECORDING_GET_COORD (``uiV>b``): false for an index at or past the count (unsigned compare, so a
  negative index too) or a recording that is not loaded; the point is copied as one 16-byte vector.
* WAYPOINT_RECORDING_GET_CLOSEST_WAYPOINT (``uwIqq>b``): 6 slots, hash, packed coord, int* out, then **start index
  and end index** (both read 32-bit; nativedb has no such slots). End -1 searches to the last point. True when an
  index was found; the out-int is written only when the recording is loaded. The search is
  ``gta6mod.race.closest_index``.
* GET_WAYPOINT_DISTANCE_ALONG_ROUTE (``ui>f``): summed 3D length from point 0 to ``min(index, count - 1)``; 0 for a
  negative index or a recording that is not loaded (``gta6mod.race.distance_along``).

All are ``observed`` natives: a real backend refuses them unless the runtime allows unverified natives or the mod
opted in (``Mod.allow_observed(route.NATIVES)``). None of this has run in game (gap G-132).
"""
from __future__ import annotations

from typing import Generator

from ..types import Vector3
from . import names as n
from .core import hash_of, now, wait

#: The natives this module calls (for ``Mod.allow_observed``).
NATIVES = (
    "TASK.REQUEST_WAYPOINT_RECORDING",
    "TASK.GET_IS_WAYPOINT_RECORDING_LOADED",
    "TASK.REMOVE_WAYPOINT_RECORDING",
    "TASK.WAYPOINT_RECORDING_GET_NUM_POINTS",
    "TASK.WAYPOINT_RECORDING_GET_COORD",
    "TASK.WAYPOINT_RECORDING_GET_CLOSEST_WAYPOINT",
    "TASK.GET_WAYPOINT_DISTANCE_ALONG_ROUTE",
)

#: A point count past this is refused (the game stores the count as a u16).
MAX_POINTS = 0xFFFF


def _vec(v) -> Vector3:
    return v if isinstance(v, Vector3) else Vector3(*v)


class Recording:
    """One waypoint recording, by hash. Holds no game state of its own beyond the hash."""

    __slots__ = ("hash",)

    def __init__(self, recording):
        self.hash = hash_of(recording)

    def __repr__(self) -> str:
        return f"Recording(0x{self.hash:08x})"

    # -- streaming ----------------------------------------------------------------
    def request(self) -> None:
        n.task.request_waypoint_recording(self.hash)

    @property
    def is_loaded(self) -> bool:
        return n.task.get_is_waypoint_recording_loaded(self.hash)

    def remove(self) -> None:
        """Release the request (REMOVE_WAYPOINT_RECORDING)."""
        n.task.remove_waypoint_recording(self.hash)

    def load(self, timeout_ms: int = 5000) -> Generator:
        """Generator: request and wait until loaded; on timeout remove the request again and return False."""
        self.request()
        deadline = now() + max(0, int(timeout_ms))
        while not self.is_loaded:
            if now() >= deadline:
                self.remove()
                return False
            yield wait(0)
        return True

    # -- reading ------------------------------------------------------------------
    def point_count(self) -> int | None:
        """Number of points, or None when the recording is not loaded."""
        ok, count = n.task.waypoint_recording_get_num_points(self.hash)
        if not ok:
            return None
        count = int(count)
        if not 0 <= count <= MAX_POINTS:
            raise ValueError(f"{self!r}: implausible point count {count}")
        return count

    def point(self, index: int) -> Vector3 | None:
        """Point ``index``, or None when out of range or not loaded."""
        ok, v = n.task.waypoint_recording_get_coord(self.hash, int(index))
        return v if ok else None

    def points(self) -> list[Vector3]:
        """Every point, in order; [] when not loaded. Raises if a point inside the count cannot be read."""
        count = self.point_count()
        out: list[Vector3] = []
        for i in range(count or 0):
            p = self.point(i)
            if p is None:
                raise RuntimeError(f"{self!r}: point {i} of {count} not readable")
            out.append(p)
        return out

    def closest(self, pos, start: int = 0, end: int = -1) -> int | None:
        """Index of the point nearest ``pos`` among ``start`` .. ``end`` (-1: to the last point), or None."""
        ok, idx = n.task.waypoint_recording_get_closest_waypoint(self.hash, _vec(pos), int(start), int(end))
        return int(idx) if ok else None

    def distance_along(self, index: int) -> float:
        """Route length from point 0 to point ``index`` (0 when not loaded)."""
        return n.task.get_waypoint_distance_along_route(self.hash, int(index))
