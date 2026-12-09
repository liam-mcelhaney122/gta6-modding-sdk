"""AI driving (ai.drive): vehicle drive tasks for opponents, over the hash-named 1.0.2.1 handlers.

    from gta6mod.game import ai
    ai.racer_setup(driver)                                   # the activity library's racer recipe
    ai.follow_recording(driver, car, rec, start_index=0)     # drive a waypoint recording
    ai.override_playback_speed(car, 25.0)
    ai.drive_to_coord(driver, car, (x, y, z), 22.35)
    ai.clear_vehicle_tasks(car)

Slot layouts are the handlers' (static RE, findings/races/00 §5, 01, 02 §2, sdk/docs/race.md), defaults are what the
game's own scripts pass where a site was read. Arguments whose meaning is not established keep an honest raw name
and the scripts' value as default. **Driving styles and flags are raw ints**: no bit is confirmed, so there are no
named flag constants, only the values read at script sites (``STYLE_*`` below, named after where they were read).

Not wrapped on purpose (sdk/docs/race.md): SET_DRIVE_TASK_MAX_CRUISE_SPEED (the hash-named handler 0x1444c2e30
resolves the ped and does nothing else in 1.0.2.1; the three same-named PED/UNKNOWN handlers are doubtful aliases),
TASK_VEHICLE_DRIVE_TO_DESTINATION / _MISSION* (layout not read), CLEAR_PED_TASKS (slot 2 bool meaning unknown).

Every native here is ``observed``: a real backend refuses it unless the runtime allows unverified natives or the
mod opted in (``Mod.allow_observed(ai.NATIVES)``). None of this has run in game (gap G-132).
"""
from __future__ import annotations

from ..types import Vector3
from . import names as n
from .core import hash_of

#: The natives this module calls (for ``Mod.allow_observed``).
NATIVES = (
    "TASK.TASK_VEHICLE_DRIVE_TO_COORD",
    "TASK.TASK_VEHICLE_FOLLOW_WAYPOINT_RECORDING",
    "TASK.TASK_VEHICLE_DRIVE_WANDER",
    "TASK.SET_DRIVE_TASK_CRUISE_SPEED",
    "TASK.SET_DRIVE_TASK_DRIVING_STYLE",
    "TASK.VEHICLE_WAYPOINT_PLAYBACK_OVERRIDE_SPEED",
    "TASK.VEHICLE_WAYPOINT_PLAYBACK_USE_DEFAULT_SPEED",
    "TASK.VEHICLE_WAYPOINT_PLAYBACK_PAUSE",
    "TASK.VEHICLE_WAYPOINT_PLAYBACK_RESUME",
    "TASK.GET_VEHICLE_WAYPOINT_PROGRESS",
    "TASK._CLEAR_VEHICLE_TASKS",
    "PED.SET_DRIVER_RACING_MODIFIER",
    "PED.SET_DRIVER_ABILITY",
    "PED.SET_DRIVER_AGGRESSIVENESS",
)

# Values read at script sites. Their bits are not decoded; they are named after where they were read.
#: SET_DRIVE_TASK_DRIVING_STYLE in the activity library's racer setup (9edaab12 func_44dcd, findings/races/02 §2).
STYLE_ACTIVITY_RACER = 0xAB00
#: TASK_VEHICLE_FOLLOW_WAYPOINT_RECORDING slot 5 in the activity library (9edaab12 func_d7763).
STYLE_ACTIVITY_FOLLOW = 0x2204
#: TASK_VEHICLE_DRIVE_WANDER slot 5 in ``freewaychallenge`` (findings/races/00 §4.3).
STYLE_FREEWAY_WANDER = 0x00100017


def _h(x) -> int:
    """A 16-byte handle from an entity wrapper or a raw handle."""
    return int(getattr(x, "handle", x))


def _vec(v) -> Vector3:
    return v if isinstance(v, Vector3) else Vector3(*v)


def drive_to_coord(ped, vehicle, coord, speed: float, driving_flags: int = 0, stop_range: float = 1.0,
                   p7: int = 0, straight_line_dist: float = -1.0) -> None:
    """TASK_VEHICLE_DRIVE_TO_COORD (handler 0x1444c9120, 12 slots): ped 0-1, vehicle 2-3, packed coord 4-5, speed
    (slot 6, float, m/s by the GTA V reading), ``p7`` (slot 7: the value 2 adds internal flag 0x400; meaning
    unknown), slot 8 (never read: 0), ``driving_flags`` (slot 9, passed with the coord to the route planner, raw),
    ``stop_range`` (slot 10, float), ``straight_line_dist`` (slot 11, float: a negative value becomes 20.0). A z of
    -200 or below is replaced by the ground height at x, y. Defaults are the activity library's site (9edaab12
    func_11446c: speed 22.35, then 0, 0, 0, 1.0, -1.0)."""
    n.task.vehicle_drive_to_coord(_h(ped), _h(vehicle), _vec(coord), float(speed), int(p7), 0, int(driving_flags),
                                  float(stop_range), float(straight_line_dist))


def follow_recording(ped, vehicle, recording, start_index: int = 0, driving_style: int = STYLE_ACTIVITY_FOLLOW,
                     flags: int = 0, p8: int = -1, p9: float = -1.0, p10: bool = False,
                     stopping_dist: float = 2.0, p19: int = 30, p23: float = -1.0) -> None:
    """TASK_VEHICLE_FOLLOW_WAYPOINT_RECORDING (handler 0x144a95de0 -> 0x144a99f10, 24 slots): ped 0-1, vehicle 2-3,
    recording hash (slot 4), ``driving_style`` (5), ``start_index`` (6), ``flags`` (7), ``p8`` (8), ``p9`` (9),
    ``p10`` (10, bool), ``stopping_dist`` (11), slots 12-14 = 0, slot 15 = -1, slots 16-18 = 0 (one 24-byte block),
    ``p19`` (19), slots 20-22 = 0, ``p23`` (23).

    Defaults are the activity library's site (9edaab12 func_d7763, findings/races/02 §2): style 0x2204, flags with
    bit 2 set when the start index is -1 (applied here), p8 -1, stopping distance 2.0, p19 30, p23 -1.0. ``p9`` and
    ``p10`` are caller values at that site: their defaults (-1.0, False) are assumptions, not read values."""
    start_index = int(start_index)
    if start_index == -1:
        flags = int(flags) | 2
    n.task.vehicle_follow_waypoint_recording(
        _h(ped), _h(vehicle), hash_of(recording), int(driving_style), start_index, int(flags), int(p8), float(p9),
        bool(p10), float(stopping_dist), 0, 0, 0.0, -1, 0, 0, 0, int(p19), 0.0, 0, 0.0, float(p23))


def wander(ped, vehicle, speed: float, driving_style: int = STYLE_FREEWAY_WANDER, p6: bool = False) -> None:
    """TASK_VEHICLE_DRIVE_WANDER (handler 0x1444c9430): ped, vehicle, speed (slot 4, float), style (slot 5, raw),
    slot 6 read as a bool. ``freewaychallenge`` passes (50.0, 0x00100017, 0)."""
    n.task.vehicle_drive_wander(_h(ped), _h(vehicle), float(speed), int(driving_style), 1 if p6 else 0)


def set_cruise_speed(ped, speed: float) -> None:
    """SET_DRIVE_TASK_CRUISE_SPEED (handler 0x1444c2d50 -> 0x1444eef40): reaches the drive task only when ``ped``
    is the driver of a vehicle that has one; otherwise nothing happens."""
    n.task.set_drive_task_cruise_speed(_h(ped), float(speed))


def set_driving_style(ped, style: int) -> None:
    """SET_DRIVE_TASK_DRIVING_STYLE (handler 0x1444c2db0 -> 0x1420f4370): raw style int (see ``STYLE_*``)."""
    n.task.set_drive_task_driving_style(_h(ped), int(style))


def override_playback_speed(vehicle, speed: float) -> None:
    """VEHICLE_WAYPOINT_PLAYBACK_OVERRIDE_SPEED (handler 0x144a96f40): vehicle, speed (float slot 2)."""
    n.task.vehicle_waypoint_playback_override_speed(_h(vehicle), float(speed))


def use_default_playback_speed(vehicle) -> None:
    n.task.vehicle_waypoint_playback_use_default_speed(_h(vehicle))


def pause_playback(vehicle) -> None:
    n.task.vehicle_waypoint_playback_pause(_h(vehicle))


def resume_playback(vehicle) -> None:
    n.task.vehicle_waypoint_playback_resume(_h(vehicle))


def playback_progress(vehicle) -> int:
    """GET_VEHICLE_WAYPOINT_PROGRESS: an int (the recording point reached, by the GTA V reading; not confirmed)."""
    return n.task.get_vehicle_waypoint_progress(_h(vehicle))


def clear_vehicle_tasks(vehicle) -> None:
    """_CLEAR_VEHICLE_TASKS (handler 0x1444bd7d0 -> 0x145e538a0): takes the vehicle; the scripts call it before
    re-tasking a driver (``freewaychallenge``)."""
    n.task.clear_vehicle_tasks(_h(vehicle))


def racer_setup(ped, ability: float = 1.0, aggressiveness: float = 1.0, racing_modifier: float = 1.0,
                style: int = STYLE_ACTIVITY_RACER) -> None:
    """The driver part of the activity library's racer setup (9edaab12 func_44dcd with its flag on): racing
    modifier, ability and aggressiveness 1.0, then driving style 0xAB00. The 18 ped config flags that function also
    sets are not applied here (their meaning is not established). Values read; effect not seen in game."""
    p = _h(ped)
    n.ped.set_driver_racing_modifier(p, float(racing_modifier))
    n.ped.set_driver_ability(p, float(ability))
    n.ped.set_driver_aggressiveness(p, float(aggressiveness))
    n.task.set_drive_task_driving_style(p, int(style))
