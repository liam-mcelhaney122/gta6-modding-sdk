"""The player, the world, the clock and controls."""
from __future__ import annotations

from typing import Generator

from ..controls import Control, ControlGroup
from ..types import Vector3
from . import names as n
from .core import hash_of, now, wait
from .entities import Ped, Vehicle, _vec


class _Player:
    """The local player."""

    def ped(self) -> Ped:
        return Ped(n.player.ped_id())

    def id(self) -> int:
        """Player index: GET_PLAYER_INDEX (observed handler 0x144501320), which takes the PLAYER_ID role in
        GTA VI scripts: it returns 0, and its result is what scripts pass in 1-slot player-index arguments
        (findings/phase5/30_script_layer_evidence.md, G-082)."""
        return n.player.get_index()

    def position(self) -> Vector3:
        return self.ped().position

    def vehicle(self) -> Vehicle | None:
        return self.ped().vehicle()

    def vehicle_state(self):
        """Seat, vehicle id, in play, aircraft, cinematic camera in one pass (``gta6mod.vehicle.VehicleState``):
        memory reads in the runtime (API 0.6), no natives. sdk/docs/vehicle.md."""
        from .. import vehicle as _v
        return _v.state()

    def drivetrain(self):
        """The script layer's hold on the drivetrain of the vehicle the player drives (``gta6mod.vehicle.Hold``): read
        it, set targets that stay until released (refreshed every tick). Released when the script host stops; a
        ``Mod`` should use ``m.drivetrain()``, which its ``stop()`` releases. sdk/docs/vehicle.md."""
        from .. import vehicle as _v
        reg = _v.holds()
        return reg.get("player", lambda: _v.Hold(reg))

    def teleport(self, pos, heading: float | None = None, with_vehicle: bool = True) -> None:
        """Move the player, or the vehicle the player is in when ``with_vehicle`` is true."""
        ped = self.ped()
        target = (ped.vehicle() if with_vehicle else None) or ped
        target.position = _vec(pos)
        if heading is not None:
            target.heading = heading

    # GET/CLEAR_PLAYER_WANTED_LEVEL take the player *ped*, not the player index: the handlers pass both argument
    # slots as one 16-byte handle to the ped resolver 0x14526e340, and a non-ped argument resolves to null, so the
    # level reads 0 and nothing is cleared (re-db script-vm.param_types.json, G-090).
    def wanted_level(self) -> int:
        return n.player.get_wanted_level(self.ped().handle)

    def clear_wanted(self) -> None:
        n.player.clear_wanted_level(self.ped().handle)

    def set_wanted(self, level: int) -> None:
        """SET_PLAYER_WANTED_LEVEL (medium, findings/phase5/32): request wanted level ``level`` for the player ped.
        The handler resolves the ped with the same resolver as GET/CLEAR (G-090) and calls
        ``player.wanted.request_level`` (``0x142367480``) with three fixed flags of unknown meaning; level 0 takes
        the clear path. Whether the level applies in the same frame, and whether the max wanted level caps it,
        is not established. Unverified live."""
        n.player.set_wanted_level(self.ped().handle, int(level))

    def max_wanted(self) -> int:
        return n.player.get_max_wanted_level()

    def set_max_wanted(self, level: int) -> None:
        n.player.set_max_wanted_level(int(level))


class _World:
    def waypoint(self) -> Vector3 | None:
        """The map waypoint, or None when none is set. Its z may be 0; probe the ground before using it."""
        if not n.map.is_waypoint_active():
            return None
        return n.map.get_waypoint_coords()

    def request_collision(self, pos) -> None:
        p = _vec(pos)
        n.streaming.request_collision_at_coord(p)

    def ground_z(self, x: float, y: float, probe_z: float = 1000.0) -> float | None:
        """One ground probe straight down from ``probe_z``. None when there is no loaded ground there."""
        found, z, _normal = n.misc.get_ground_z_and_normal_for_3d_coord(Vector3(float(x), float(y), float(probe_z)))
        return z if found else None

    def find_ground(self, x: float, y: float, timeout_ms: int = 1500,
                    probe_z: float = 1000.0) -> Generator[object, None, float | None]:
        """Request collision at (x, y) and probe until ground is found. ``z = yield from world.find_ground(x, y)``."""
        deadline = now() + timeout_ms
        while True:
            self.request_collision(Vector3(x, y, probe_z))
            z = self.ground_z(x, y, probe_z)
            if z is not None or now() > deadline:
                return z
            yield wait(0)

    def set_time_scale(self, scale: float) -> None:
        n.misc.set_time_scale(float(scale))

    def add_relationship_group(self, name) -> int | None:
        """ADD_RELATIONSHIP_GROUP (medium, findings/phase5/32): find or create the relationship group ``name`` (a
        name or an int, see ``hash_of``; GTA VI passes a 32-bit hash where GTA V took a string) and return the
        group hash the handler writes back, or None when it returns false (it does for name 0). The group is a
        script resource of the calling script's thread. Unverified live."""
        ok, group = n.ped.add_relationship_group(hash_of(name))
        return group & 0xFFFFFFFF if ok else None

    def remove_relationship_group(self, group) -> None:
        """REMOVE_RELATIONSHIP_GROUP: release a group made by ``add_relationship_group`` (its handler finds the
        same group table and releases the same script resource type, findings/phase5/32). Unverified live."""
        n.ped.remove_relationship_group(hash_of(group))


class _Clock:
    def time(self) -> tuple[int, int, int]:
        return n.clock.get_hours(), n.clock.get_minutes(), n.clock.get_seconds()

    def set_time(self, hours: int, minutes: int = 0, seconds: int = 0) -> None:
        n.clock.set_time(int(hours), int(minutes), int(seconds), 0)

    def add(self, hours: int = 0, minutes: int = 0, seconds: int = 0) -> None:
        n.clock.add_to_clock_time(int(hours), int(minutes), int(seconds))

    def pause(self, on: bool = True) -> None:
        n.clock.pause(bool(on), 0)


class _Controls:
    """Input queries. ``action`` is a ``Control`` member, a script key (int) or an ``"INPUT_*"`` name; ``pad`` is
    the control group (``ControlGroup``, default PLAYER_CONTROL). Method: sdk/docs/api/controls.md."""

    def just_pressed(self, action, pad: int = ControlGroup.PLAYER_CONTROL) -> bool:
        return n.pad.is_control_just_pressed(int(pad), action)

    def pressed(self, action, pad: int = ControlGroup.PLAYER_CONTROL) -> bool:
        return n.pad.is_control_pressed(int(pad), action)

    def just_released(self, action, pad: int = ControlGroup.PLAYER_CONTROL) -> bool:
        return n.pad.is_control_just_released(int(pad), action)

    def released(self, action, pad: int = ControlGroup.PLAYER_CONTROL) -> bool:
        return n.pad.is_control_released(int(pad), action)

    def normal(self, action, pad: int = ControlGroup.PLAYER_CONTROL) -> float:
        """Analogue value of the action (axis or trigger), as GET_CONTROL_NORMAL returns it."""
        return n.pad.get_control_normal(int(pad), action)

    def disable(self, action, pad: int = ControlGroup.PLAYER_CONTROL) -> None:
        """Disable an action for this frame (call every tick to keep it disabled)."""
        n.pad.disable_control_action(int(pad), action, False)

    def enable(self, action, pad: int = ControlGroup.PLAYER_CONTROL) -> None:
        n.pad.enable_control_action(int(pad), action, False)


def vibrate(duration_ms: int, strength: float = 1.0, pad: int = 0) -> None:
    """Rumble the pad: SET_CONTROL_SHAKE(pad, duration_ms, frequency), frequency = strength 0..1 scaled to 0..255 (rounded half up).

    The native is observed by hash (48B3886C1358D0D5, handler 0x144bdbe10, 'iii>n'); its argument meanings are GTA V's
    (control, duration ms, frequency 0..255). Unverified live: whether GTA VI's pad shakes, and the scale of the third
    argument, are not established (sdk/docs/vehicle.md)."""
    s = 0.0 if strength != strength else min(max(float(strength), 0.0), 1.0)
    n.pad.set_control_shake(int(pad), max(0, int(duration_ms)), int(s * 255 + 0.5))   # rounded half up, as the Luau twin


player = _Player()
world = _World()
clock = _Clock()
controls = _Controls()
