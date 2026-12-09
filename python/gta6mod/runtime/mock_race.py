"""Mock waypoint recordings, AI drive tasks and blips (sdk/docs/race.md, "Mock world").

The same rules as runtime/src/mock_world.cpp (the C mock behind g6_luau_runner and g6_python_test), so a race mod
logs the same lines in both. Not a model of GTA VI's driving AI: cars move along the recording's polyline (or
straight to a coordinate) at a fixed speed, every tick, and nothing else.

* Recordings: two, by hash. ``MOCK_ROUTE_LOOP`` (joaat ``g6_mock_race_loop``): a 100 x 50 m rectangle at z 15
  starting at (-1000, -1990), points every 10 m, the last point equal to the first (31 points, 300 m).
  ``MOCK_ROUTE_SPRINT`` (joaat ``g6_mock_race_sprint``): 30 points every 10 m from (-1000, -1990) towards +y.
  Recording speed 20 m/s at every point. REQUEST loads one 100 ms later; unknown hashes never load; REMOVE unloads.
  The readers follow the handlers (``gta6mod.race.closest_index`` / ``distance_along``).
* Drive tasks (one per vehicle; a new task replaces the old): follow-recording needs a loaded recording and the
  ped in that vehicle; it starts at ``start_index`` (-1: the nearest point), moves at the override speed if one
  was set for the vehicle (VEHICLE_WAYPOINT_PLAYBACK_OVERRIDE_SPEED), else the cruise speed if set, else the
  recording speed, and ends at the last point (``drive task done``). Drive-to-coord moves straight at its speed and
  ends within its stop range. Wander only records the task (the car stays). A frozen vehicle does not move. Each
  tick the car's velocity is its direction times its speed (0 when stopped) and its heading points along it.
  Positions are kept in double precision by the task and stored rounded to float32 in the entity.
* GET_VEHICLE_WAYPOINT_PROGRESS: the last point index a follow task reached, -1 without one.
* Blips: ids from 1; DOES_BLIP_EXIST, GET/SET_BLIP_COORDS, SET_BLIP_SPRITE, BLIP_ADD_MODIFIER (true for an
  existing blip). Style, sprite and modifier hashes are stored, not interpreted. REMOVE_BLIP (in/out ``J``) reads the
  id through the pointer; an existing blip is removed (``blip N removed``) and 0 is written back, any other id is
  left as it was (the game writes 0 only when its remove call succeeds, 0x145e53355).
"""
from __future__ import annotations

import math
import struct
from dataclasses import dataclass, field

from ..joaat import joaat
from ..race import closest_index, distance_along
from ..types import Vector3

RECORDING_LOAD_MS = 100
RECORDING_SPEED = 20.0
MOCK_ROUTE_LOOP = joaat("g6_mock_race_loop")
MOCK_ROUTE_SPRINT = joaat("g6_mock_race_sprint")


def _loop_points() -> list[tuple[float, float, float]]:
    x0, y0, z = -1000.0, -1990.0, 15.0
    pts = [(x0 + 10.0 * i, y0, z) for i in range(10)]
    pts += [(x0 + 100.0, y0 + 10.0 * i, z) for i in range(5)]
    pts += [(x0 + 100.0 - 10.0 * i, y0 + 50.0, z) for i in range(10)]
    pts += [(x0, y0 + 50.0 - 10.0 * i, z) for i in range(5)]
    pts.append((x0, y0, z))
    return pts


MOCK_RECORDINGS: dict[int, list[tuple[float, float, float]]] = {
    MOCK_ROUTE_LOOP: _loop_points(),
    MOCK_ROUTE_SPRINT: [(-1000.0, -1990.0 + 10.0 * i, 15.0) for i in range(30)],
}


def f32(v: float) -> float:
    return struct.unpack("<f", struct.pack("<f", float(v)))[0]


@dataclass
class DriveTask:
    kind: str                     # "follow" | "goto" | "wander"
    ped: int
    x: float
    y: float
    z: float
    speed: float = 0.0            # goto / wander: the task's speed; follow: unused (see MockRace.follow_speed)
    rec: int = 0
    target: int = 0               # follow: next point index
    progress: int = -1            # follow: last point index reached
    tx: float = 0.0
    ty: float = 0.0
    tz: float = 0.0
    stop_range: float = 0.0
    style: int = 0


@dataclass
class MockRace:
    loading: dict[int, int] = field(default_factory=dict)     # recording -> ms when loaded
    tasks: dict[int, DriveTask] = field(default_factory=dict)  # vehicle -> task
    override: dict[int, float] = field(default_factory=dict)   # vehicle -> playback speed override
    paused: set[int] = field(default_factory=set)
    cruise: dict[int, float] = field(default_factory=dict)     # vehicle -> cruise speed (SET_DRIVE_TASK_CRUISE_SPEED)
    styles: dict[int, int] = field(default_factory=dict)       # ped -> driving style
    driver: dict[int, tuple[float, float, float]] = field(default_factory=dict)  # ped -> (modifier, ability, aggr.)
    blips: dict[int, dict] = field(default_factory=dict)
    next_blip: int = 1

    def loaded(self, rec: int, now: int) -> bool:
        t = self.loading.get(rec & 0xFFFFFFFF)
        return t is not None and now >= t

    def follow_speed(self, veh: int) -> float:
        if veh in self.override:
            return self.override[veh]
        if veh in self.cruise:
            return self.cruise[veh]
        return RECORDING_SPEED


def install(backend) -> None:
    from .marshal import (float_slot, read_int_ptr, slot_float, slot_int, slots_entity, slots_vec3, vec3_packed_slots,
                          write_int_ptr)
    from .mock import write_int_out, write_vec3_out

    w = backend.world
    race = backend.race

    def ent(s, i=0):
        return w.entities.get(slots_entity(s[i], s[i + 1]))

    def log(msg: str) -> None:
        backend.log("INFO", "mock", msg)

    def rec_points(h: int):
        h &= 0xFFFFFFFF
        return MOCK_RECORDINGS.get(h) if race.loaded(h, backend.clock_ms) else None

    # -- recordings ------------------------------------------------------------
    def request(b, s, r):
        h = s[0] & 0xFFFFFFFF
        if h in MOCK_RECORDINGS:
            race.loading.setdefault(h, b.clock_ms + RECORDING_LOAD_MS)

    def is_loaded(b, s, r):
        r[0] = 1 if race.loaded(s[0], b.clock_ms) else 0

    def remove(b, s, r):
        race.loading.pop(s[0] & 0xFFFFFFFF, None)

    def num_points(b, s, r):  # 'uI>b': 0 first, the count when loaded
        write_int_out(s[1], 0)
        pts = rec_points(s[0])
        if pts is not None:
            write_int_out(s[1], len(pts))
            r[0] = 1

    def get_coord(b, s, r):  # 'uiV>b': unsigned index compare
        pts = rec_points(s[0])
        i = s[1] & 0xFFFFFFFF
        if pts is not None and i < len(pts):
            write_vec3_out(s[2], Vector3(*pts[i]))
            r[0] = 1

    def closest(b, s, r):  # 'uwIqq>b': hash, packed coord 1-2, int* 3, start 4, end 5 (32-bit)
        pts = rec_points(s[0])
        if pts is None:
            return
        idx = closest_index(pts, slots_vec3(s, 1), slot_int(s[4]), slot_int(s[5]))
        write_int_out(s[3], idx & 0xFFFFFFFF)
        r[0] = 1 if idx >= 0 else 0

    def dist_along(b, s, r):  # 'ui>f'
        pts = rec_points(s[0])
        r[0] = float_slot(distance_along(pts, slot_int(s[1])) if pts is not None else 0.0)

    def speed_at(b, s, r):
        pts = rec_points(s[0])
        r[0] = float_slot(RECORDING_SPEED if pts is not None and 0 <= slot_int(s[1]) < len(pts) else 0.0)

    # -- drive tasks -----------------------------------------------------------
    def new_task(veh, kind: str, ped: int) -> DriveTask:
        return DriveTask(kind, ped, veh.pos.x, veh.pos.y, veh.pos.z)

    def follow(b, s, r):  # 24 slots: ped 0-1, vehicle 2-3, recording 4, style 5, start 6, flags 7, ...
        ped, veh = ent(s, 0), ent(s, 2)
        rec = s[4] & 0xFFFFFFFF
        pts = rec_points(rec)
        if not ped or not veh or ped.vehicle != veh.handle or pts is None:
            log(f"drive task refused 0x{s[2]:x}: follow 0x{rec:08x}")
            return
        start = slot_int(s[6])
        if start == -1:
            start = closest_index(pts, veh.pos)
        start = min(max(start, 0), len(pts) - 1)
        t = new_task(veh, "follow", ped.handle)
        t.rec, t.target, t.style = rec, start, slot_int(s[5])
        race.tasks[veh.handle] = t
        log(f"drive task follow 0x{veh.handle:x}: recording 0x{rec:08x} from point {start} style 0x{t.style & 0xFFFFFFFF:x}")

    def goto(b, s, r):  # 12 slots: ped, vehicle, coord 4-5, speed 6, p7, -, flags 9, stop range 10, 11
        ped, veh = ent(s, 0), ent(s, 2)
        if not ped or not veh or ped.vehicle != veh.handle:
            log(f"drive task refused 0x{s[2]:x}: goto")
            return
        c = slots_vec3(s, 4)
        t = new_task(veh, "goto", ped.handle)
        t.tx, t.ty, t.tz = c.x, c.y, c.z
        t.speed, t.stop_range, t.style = slot_float(s[6]), slot_float(s[10]), slot_int(s[9])
        race.tasks[veh.handle] = t
        log(f"drive task goto 0x{veh.handle:x}: {c.x:.1f} {c.y:.1f} {c.z:.1f} speed {t.speed:.1f}")

    def wander(b, s, r):  # ped, vehicle, speed 4, style 5, bool 6
        ped, veh = ent(s, 0), ent(s, 2)
        if not ped or not veh or ped.vehicle != veh.handle:
            log(f"drive task refused 0x{s[2]:x}: wander")
            return
        t = new_task(veh, "wander", ped.handle)
        t.speed, t.style = slot_float(s[4]), slot_int(s[5])
        race.tasks[veh.handle] = t
        log(f"drive task wander 0x{veh.handle:x}: speed {t.speed:.1f} style 0x{t.style & 0xFFFFFFFF:x}")

    def driven_vehicle(ped_slots):
        p = ent(ped_slots, 0)
        if not p or not p.vehicle or p.vehicle not in race.tasks:
            return None
        return p.vehicle

    def cruise_speed(b, s, r):  # reaches the task only when the ped drives a vehicle that has one
        v = driven_vehicle(s)
        if v is not None:
            race.cruise[v] = slot_float(s[2])

    def driving_style(b, s, r):
        p = ent(s)
        if p and p.kind == "ped":
            race.styles[p.handle] = slot_int(s[2])

    def driver_value(k: int):
        def fn(b, s, r):
            p = ent(s)
            if p and p.kind == "ped":
                vals = list(race.driver.get(p.handle, (0.0, 0.0, 0.0)))
                vals[k] = slot_float(s[2])
                race.driver[p.handle] = tuple(vals)
        return fn

    def override_speed(b, s, r):
        v = ent(s)
        if v and v.kind == "vehicle":
            race.override[v.handle] = slot_float(s[2])

    def default_speed(b, s, r):
        v = ent(s)
        if v:
            race.override.pop(v.handle, None)

    def pause(on: bool):
        def fn(b, s, r):
            v = ent(s)
            if v:
                (race.paused.add if on else race.paused.discard)(v.handle)
        return fn

    def progress(b, s, r):
        v = ent(s)
        t = race.tasks.get(v.handle) if v else None
        r[0] = (t.progress if t is not None and t.kind == "follow" else -1) & 0xFFFFFFFF

    def clear_vehicle_tasks(b, s, r):
        v = ent(s)
        if v and race.tasks.pop(v.handle, None) is not None:
            v.velocity = Vector3()
            log(f"drive tasks cleared 0x{v.handle:x}")

    # -- blips -------------------------------------------------------------------
    def blip_add(b, s, r):  # 'uw>i'
        bid = race.next_blip
        race.next_blip += 1
        p = slots_vec3(s, 1)
        race.blips[bid] = {"style": s[0] & 0xFFFFFFFF, "pos": p, "sprite": 0, "mods": set()}
        log(f"blip {bid} added: style 0x{s[0] & 0xFFFFFFFF:08x} at {p.x:.1f} {p.y:.1f} {p.z:.1f}")
        r[0] = bid

    def blip(s):
        return race.blips.get(slot_int(s[0]))

    def blip_exists(b, s, r):
        r[0] = 1 if blip(s) is not None else 0

    def blip_coords(b, s, r):
        bl = blip(s)
        r[0], r[1] = vec3_packed_slots(bl["pos"] if bl else Vector3())

    def blip_set_coords(b, s, r):
        bl = blip(s)
        if bl is not None:
            bl["pos"] = slots_vec3(s, 1)

    def blip_sprite(b, s, r):
        bl = blip(s)
        if bl is not None:
            bl["sprite"] = s[1] & 0xFFFFFFFF

    def blip_modifier(b, s, r):
        bl = blip(s)
        if bl is not None:
            bl["mods"].add(s[1] & 0xFFFFFFFF)
            r[0] = 1

    def blip_remove(b, s, r):  # 'J>n': the id through a pointer, 0 written back once removed
        bid = read_int_ptr(s[0])
        if race.blips.pop(bid, None) is not None:
            log(f"blip {bid} removed")
            write_int_ptr(s[0], 0)

    for h, fn in {
        0x9EEFB62EB27B5792: request,          # REQUEST_WAYPOINT_RECORDING
        0xCB4E8BE8A0063C5D: is_loaded,        # GET_IS_WAYPOINT_RECORDING_LOADED
        0xFF1B8B4AA1C25DC8: remove,           # REMOVE_WAYPOINT_RECORDING
        0x5343532C01A07234: num_points,       # WAYPOINT_RECORDING_GET_NUM_POINTS
        0x2FB897405C90B361: get_coord,        # WAYPOINT_RECORDING_GET_COORD
        0xB629A298081F876F: closest,          # WAYPOINT_RECORDING_GET_CLOSEST_WAYPOINT
        0xA5B769058763E497: dist_along,       # GET_WAYPOINT_DISTANCE_ALONG_ROUTE
        0x005622AEBC33ACA9: speed_at,         # WAYPOINT_RECORDING_GET_SPEED_AT_POINT
        0x3123FAA6DB1CF7ED: follow,           # TASK_VEHICLE_FOLLOW_WAYPOINT_RECORDING
        0xE2A2AA2F659D77A7: goto,             # TASK_VEHICLE_DRIVE_TO_COORD
        0x480142959D337D00: wander,           # TASK_VEHICLE_DRIVE_WANDER
        0x5C9B84BD7D31D908: cruise_speed,     # SET_DRIVE_TASK_CRUISE_SPEED
        0xDACE1BE37D88AF67: driving_style,    # SET_DRIVE_TASK_DRIVING_STYLE
        0xDED5AF5A0EA4B297: driver_value(0),  # SET_DRIVER_RACING_MODIFIER
        0xB195FFA8042FC5C3: driver_value(1),  # SET_DRIVER_ABILITY
        0xA731F608CA104E3C: driver_value(2),  # SET_DRIVER_AGGRESSIVENESS
        0x121F0593E0A431D7: override_speed,   # VEHICLE_WAYPOINT_PLAYBACK_OVERRIDE_SPEED
        0x5CEB25A7D2848963: default_speed,    # VEHICLE_WAYPOINT_PLAYBACK_USE_DEFAULT_SPEED
        0x8A4E6AC373666BC5: pause(True),      # VEHICLE_WAYPOINT_PLAYBACK_PAUSE
        0xDC04FCAA7839D492: pause(False),     # VEHICLE_WAYPOINT_PLAYBACK_RESUME
        0x9824CFF8FC66E159: progress,         # GET_VEHICLE_WAYPOINT_PROGRESS
        0x141BC64C8D7C5529: clear_vehicle_tasks,  # _CLEAR_VEHICLE_TASKS
        0x554D9D53F696D002: blip_add,         # BLIP_ADD_FOR_COORDS
        0xCD82FA174080B3B1: blip_exists,      # DOES_BLIP_EXIST
        0x201C319797BDA603: blip_coords,      # GET_BLIP_COORDS
        0x4FF674F5E23D49CE: blip_set_coords,  # SET_BLIP_COORDS
        0x74F74D3207ED525C: blip_sprite,      # SET_BLIP_SPRITE
        0x662D364ABF16DE2F: blip_modifier,    # BLIP_ADD_MODIFIER
        0xF2C3C9DA47AAA54A: blip_remove,      # REMOVE_BLIP
    }.items():
        backend.register(h, fn)


def step(backend, elapsed_ms: int) -> None:
    """Move every vehicle with a drive task by ``elapsed_ms`` (after the tick's scripts, before the clock moves)."""
    race = backend.race
    w = backend.world
    dt = elapsed_ms / 1000.0
    for vh in sorted(race.tasks):
        t = race.tasks[vh]
        veh = w.entities.get(vh)
        if veh is None:
            del race.tasks[vh]
            continue
        if (f32(t.x), f32(t.y), f32(t.z)) != (veh.pos.x, veh.pos.y, veh.pos.z):  # moved by SET_ENTITY_COORDS
            t.x, t.y, t.z = veh.pos.x, veh.pos.y, veh.pos.z
        if t.kind == "wander" or veh.frozen or vh in race.paused:
            veh.velocity = Vector3()
            continue
        if t.kind == "follow":
            pts = MOCK_RECORDINGS[t.rec]
            speed = race.follow_speed(vh)
            budget = speed * dt
            dx = dy = dz = 0.0
            while budget > 0.0 and t.target < len(pts):
                px, py, pz = pts[t.target]
                ex, ey, ez = px - t.x, py - t.y, pz - t.z
                d = math.sqrt(ex * ex + ey * ey + ez * ez)
                if d <= budget:
                    t.x, t.y, t.z = px, py, pz
                    budget -= d
                    t.progress = t.target
                    t.target += 1
                    if d > 0.0:
                        dx, dy, dz = ex / d, ey / d, ez / d
                else:
                    k = budget / d
                    t.x, t.y, t.z = t.x + ex * k, t.y + ey * k, t.z + ez * k
                    dx, dy, dz = ex / d, ey / d, ez / d
                    budget = 0.0
            done = t.target >= len(pts)
        else:  # goto
            ex, ey, ez = t.tx - t.x, t.ty - t.y, t.tz - t.z
            d = math.sqrt(ex * ex + ey * ey + ez * ez)
            speed = t.speed
            step_m = speed * dt
            dx = dy = dz = 0.0
            if d > 0.0:
                dx, dy, dz = ex / d, ey / d, ez / d
                k = min(step_m, d) / d
                t.x, t.y, t.z = t.x + ex * k, t.y + ey * k, t.z + ez * k
            rx, ry, rz = t.tx - t.x, t.ty - t.y, t.tz - t.z
            done = math.sqrt(rx * rx + ry * ry + rz * rz) <= t.stop_range
        pos = Vector3(f32(t.x), f32(t.y), f32(t.z))
        veh.pos = pos
        for p in w.entities.values():
            if p.vehicle == vh:
                p.pos = pos
        if dx or dy:
            veh.heading = f32(math.degrees(math.atan2(-dx, dy)) % 360.0 + 0.0)
        if done:
            veh.velocity = Vector3()
            del race.tasks[vh]
            backend.log("INFO", "mock", f"drive task done 0x{vh:x}")
        else:
            veh.velocity = Vector3(f32(dx * speed), f32(dy * speed), f32(dz * speed))
