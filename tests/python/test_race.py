"""Race building blocks (sdk/docs/race.md): the pure progress module, the route / AI / blip wrappers on the mock
world, the per-mod status opt-in, and the street_race example.

    python -m unittest discover -s sdk/tests/python -p test_race.py -v
"""
import os
import re
import runpy
import struct
import sys
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import runtime, scenario, script  # noqa: E402
from gta6mod.game import Mod, ai, blip, registry, route, wait  # noqa: E402
from gta6mod.natives import BY_HASH  # noqa: E402
from gta6mod.race import RaceProgress, Route, closest_index, distance_along  # noqa: E402
from gta6mod.runtime.backend import NativeError  # noqa: E402
from gta6mod.runtime.mock import MockBackend  # noqa: E402
from gta6mod.runtime.mock_race import MOCK_ROUTE_LOOP, MOCK_ROUTE_SPRINT  # noqa: E402
from gta6mod.types import Vector3  # noqa: E402

EXAMPLES = os.path.join(SDK, "examples", "python")
NAME_TO_HASH = {f"{ns}.{nm}": h for h, (ns, nm, _s, _st) in BY_HASH.items()}


def f2u(f):
    return struct.unpack("<I", struct.pack("<f", f))[0]


def line(n, step=10.0):
    return [(i * step, 0.0, 0.0) for i in range(n)]


SQUARE = [(0.0, 0.0, 0.0), (100.0, 0.0, 0.0), (100.0, 100.0, 0.0), (0.0, 100.0, 0.0)]  # loop, 400 m


# ------------------------------------------------------------------------------------------------ game arithmetic
class TestGameArithmetic(unittest.TestCase):
    """closest_index / distance_along follow the handlers (0x1453532e0, 0x1455b0d40)."""

    def test_closest_whole_range(self):
        pts = line(10)
        self.assertEqual(closest_index(pts, (34.0, 1.0, 0.0)), 3)
        self.assertEqual(closest_index(pts, (-50.0, 0.0, 0.0)), 0)
        self.assertEqual(closest_index(pts, (500.0, 0.0, 0.0)), 9)

    def test_closest_first_minimum_wins(self):
        self.assertEqual(closest_index(line(10), (35.0, 0.0, 0.0)), 3)  # 3 and 4 equally far

    def test_closest_window_end_is_exclusive_span(self):
        pts = line(10)
        self.assertEqual(closest_index(pts, (90.0, 0, 0), 2, 5), 4)   # points 2, 3, 4
        self.assertEqual(closest_index(pts, (90.0, 0, 0), 2, 2), 2)   # span max(1, 0) = 1
        self.assertEqual(closest_index(pts, (90.0, 0, 0), 5, 1), 5)   # end before start: span 1
        self.assertEqual(closest_index(pts, (0.0, 0, 0), 5, -1), 5)   # -1: to the last point

    def test_closest_negative_start_keeps_its_span(self):
        # span = end - start from the unclamped start (8), then the start is clamped to 0: points 0 .. 7
        self.assertEqual(closest_index(line(10), (95.0, 0, 0), -3, 5), 7)

    def test_closest_empty_ranges(self):
        self.assertEqual(closest_index([], (0, 0, 0)), -1)
        self.assertEqual(closest_index(line(5), (0, 0, 0), 5, -1), -1)
        self.assertEqual(closest_index(line(5), (0, 0, 0), 9, 12), -1)

    def test_closest_uses_3d_distance(self):
        pts = [(0, 0, 0), (10, 0, 0), (0, 0, 9)]
        self.assertEqual(closest_index(pts, (0, 0, 8)), 2)

    def test_distance_along(self):
        pts = [(0, 0, 0), (3, 4, 0), (3, 4, 12), (3, 4, 12)]
        self.assertEqual(distance_along(pts, 0), 0.0)
        self.assertEqual(distance_along(pts, 1), 5.0)
        self.assertEqual(distance_along(pts, 2), 17.0)
        self.assertEqual(distance_along(pts, 3), 17.0)      # zero-length segment
        self.assertEqual(distance_along(pts, 99), 17.0)     # clamped to the last point
        self.assertEqual(distance_along(pts, -1), 0.0)
        self.assertEqual(distance_along([], 3), 0.0)


# ------------------------------------------------------------------------------------------------ route geometry
class TestRoute(unittest.TestCase):
    def test_closed_route_drops_duplicate_end(self):
        r = Route(SQUARE + [SQUARE[0]], closed=True)
        self.assertEqual(len(r.points), 4)
        self.assertEqual(r.length, 400.0)
        self.assertEqual(r.segment_count, 4)

    def test_open_route(self):
        r = Route(SQUARE, closed=False)
        self.assertEqual(r.length, 300.0)
        self.assertEqual(r.point_at(350.0), (0.0, 100.0, 0.0))
        self.assertEqual(r.point_at(-5.0), (0.0, 0.0, 0.0))

    def test_point_at_wraps_on_a_loop(self):
        r = Route(SQUARE, closed=True)
        self.assertEqual(r.point_at(450.0), (50.0, 0.0, 0.0))
        self.assertEqual(r.point_at(-50.0), (0.0, 50.0, 0.0))
        self.assertEqual(r.point_at(400.0), (0.0, 0.0, 0.0))

    def test_bad_routes(self):
        with self.assertRaises(ValueError):
            Route([(0, 0, 0)])
        with self.assertRaises(ValueError):
            Route([(1, 1, 1), (1, 1, 1)])

    def test_window_ignores_a_nearby_later_part(self):
        # a hairpin: out along y = 0, back along y = 6
        r = Route([(0, 0, 0), (100, 0, 0), (100, 6, 0), (0, 6, 0)])
        pos = (20.0, 3.5, 0.0)  # nearer the return leg (y = 6)
        self.assertGreater(r.project(pos).along, 150.0)
        w = r.project_window(pos, 15.0, 30.0, 60.0)
        self.assertAlmostEqual(w.along, 20.0)
        self.assertAlmostEqual(w.offset, 3.5)

    def test_window_wraps_on_a_loop(self):
        r = Route(SQUARE, closed=True)
        w = r.project_window((5.0, 1.0, 0.0), 395.0, 30.0, 60.0)
        self.assertAlmostEqual(w.along, 5.0)
        w = r.project_window((0.0, 5.0, 0.0), 10.0, 30.0, 60.0)  # behind the line: 395 m along
        self.assertAlmostEqual(w.along, 395.0)


# ------------------------------------------------------------------------------------------------ progress tracker
def drive(race, t0, t1, paths, dt=100):
    """Advance ``race`` from t0 to t1 with positions from ``paths`` {racer: f(t) -> pos}; return all events."""
    evs = []
    t = t0
    while t < t1:
        t += dt
        evs += race.update(t, {k: f(t) for k, f in paths.items()})
    return evs


def on_square(speed, start=0.0, route=None):
    route = route or Route(SQUARE, closed=True)
    return lambda t: route.point_at(start + speed * t / 1000.0)


class TestRaceProgress(unittest.TestCase):
    def setUp(self):
        self.route = Route(SQUARE, closed=True)

    def kinds(self, evs, racer=None):
        return [(e.kind, e.racer) for e in evs if racer is None or e.racer == racer]

    def test_laps_checkpoints_and_finish(self):
        race = RaceProgress(self.route, ["a"], laps=2, checkpoint_every_m=100.0)
        self.assertEqual(race.checkpoints, [100.0, 200.0, 300.0, 400.0])
        race.start(0, {"a": (0, 0, 0)})
        evs = drive(race, 0, 9000, {"a": on_square(100.0)})
        cps = [(e.checkpoint, e.lap) for e in evs if e.kind == "checkpoint"]
        self.assertEqual(cps, [(0, 1), (1, 1), (2, 1), (3, 1), (0, 2), (1, 2), (2, 2), (3, 2)])
        laps = [e for e in evs if e.kind == "lap"]
        self.assertEqual([(e.lap, round(e.lap_ms)) for e in laps], [(1, 4000), (2, 4000)])
        fin = [e for e in evs if e.kind == "finish"]
        self.assertEqual([(e.racer, e.place, round(e.time_ms)) for e in fin], [("a", 1, 8000)])
        self.assertTrue(race.complete)
        self.assertIsNone(race.next_checkpoint_point("a"))

    def test_start_behind_the_line_counts_the_extra_distance(self):
        race = RaceProgress(self.route, ["a"], laps=1)
        race.start(0, {"a": self.route.point_at(-20.0)})
        self.assertAlmostEqual(race.progress("a"), -20.0)
        evs = drive(race, 0, 5000, {"a": on_square(100.0, start=-20.0)})
        fin = [e for e in evs if e.kind == "finish"]
        self.assertEqual(round(fin[0].time_ms), 4200)  # 420 m at 100 m/s

    def test_crossings_in_one_update_are_ordered_by_interpolated_time(self):
        race = RaceProgress(self.route, ["slow", "fast"], laps=1)
        slow = on_square(100.0, start=100.0)   # starts 100 m in: finishes after 3000 ms
        fast = on_square(160.0)                # finishes after 2500 ms
        race.start(0, {"slow": slow(0), "fast": fast(0)})
        drive(race, 0, 2400, {"slow": slow, "fast": fast})
        evs = race.update(3100, {"slow": slow(3100), "fast": fast(3100)})  # both cross in this one update
        fin = [(e.racer, e.place, round(e.time_ms)) for e in evs if e.kind == "finish"]
        self.assertEqual(fin, [("fast", 1, 2500), ("slow", 2, 3000)])
        self.assertEqual(race.standings(), ["fast", "slow"])

    def test_exact_tie_keeps_the_racer_list_order(self):
        race = RaceProgress(self.route, ["b", "a"], laps=1)
        race.start(0, {"b": (0, 0, 0), "a": (0, 0, 0)})
        drive(race, 0, 4500, {"b": on_square(100.0), "a": on_square(100.0)})
        self.assertEqual([race.racers[r].place for r in ("b", "a")], [1, 2])
        self.assertEqual(race.racers["a"].finish_ms, race.racers["b"].finish_ms)

    def test_standings_while_running(self):
        race = RaceProgress(self.route, ["a", "b", "c"], laps=3)
        race.start(0, {"a": (0, 0, 0), "b": (0, 0, 0)})  # c has no position yet
        race.update(100, {"a": (10, 0, 0), "b": (20, 0, 0)})
        self.assertEqual(race.standings(), ["b", "a", "c"])
        race.update(200, {"a": (30, 0, 0), "b": (20, 0, 0), "c": (40, 0, 0)})  # c acquired, no progress event
        self.assertEqual(race.standings(), ["c", "a", "b"])
        self.assertEqual(race.position("a"), 2)

    def test_off_route_freezes_progress_and_reports(self):
        race = RaceProgress(self.route, ["a"], laps=1, off_route_m=10.0)
        race.start(0, {"a": (0, 0, 0)})
        race.update(100, {"a": (50, 0, 0)})
        evs = race.update(200, {"a": (60, 40, 0)})
        self.assertEqual(self.kinds(evs), [("off_route", "a")])
        self.assertAlmostEqual(evs[0].offset, 40.0)
        self.assertAlmostEqual(race.progress("a"), 50.0)
        self.assertEqual(race.update(300, {"a": (70, 30, 0)}), [])  # still off: no second event
        evs = race.update(400, {"a": (80, 2, 0)})
        self.assertEqual(self.kinds(evs), [("on_route", "a")])
        self.assertAlmostEqual(race.progress("a"), 80.0)

    def test_shortcut_across_the_loop_does_not_count(self):
        race = RaceProgress(self.route, ["a"], laps=1, off_route_m=10.0, ahead_m=120.0)
        race.start(0, {"a": (0, 0, 0)})
        race.update(100, {"a": (50, 0, 0)})
        evs = race.update(200, {"a": (5, 100, 0)})  # 345 m along: far beyond the window
        self.assertEqual(self.kinds(evs), [("off_route", "a")])
        self.assertAlmostEqual(race.progress("a"), 50.0)
        self.assertFalse(race.racers["a"].finished)

    def test_driving_backwards_over_the_line_and_back_counts_once(self):
        race = RaceProgress(self.route, ["a"], laps=2, checkpoint_every_m=100.0)
        race.start(0, {"a": self.route.point_at(390.0)})
        self.assertAlmostEqual(race.progress("a"), -10.0)
        evs = race.update(100, {"a": self.route.point_at(5.0)})
        self.assertEqual([e.kind for e in evs], [])  # the line at 0 is not a checkpoint; lap 1 ends at 400
        evs = race.update(200, {"a": self.route.point_at(390.0)})  # backwards across the line
        self.assertAlmostEqual(race.progress("a"), -10.0)
        evs = race.update(300, {"a": self.route.point_at(110.0)})
        self.assertEqual([(e.kind, e.checkpoint) for e in evs], [("checkpoint", 0)])
        evs = race.update(400, {"a": self.route.point_at(95.0)})  # back again: no repeat
        evs += race.update(500, {"a": self.route.point_at(115.0)})
        self.assertEqual(evs, [])

    def test_several_checkpoints_in_one_update(self):
        race = RaceProgress(self.route, ["a"], laps=1, checkpoint_every_m=50.0, ahead_m=200.0)
        race.start(0, {"a": (0, 0, 0)})
        evs = race.update(1000, {"a": self.route.point_at(160.0)})
        self.assertEqual([e.checkpoint for e in evs], [0, 1, 2])
        for e, t in zip(evs, (312.5, 625.0, 937.5)):  # 50, 100, 150 of 160 m in 1 s
            self.assertAlmostEqual(e.time_ms, t)

    def test_point_to_point_with_point_checkpoints(self):
        r = Route(line(11), closed=False)  # 100 m
        race = RaceProgress(r, ["a", "b"], checkpoints=[3, 7, 0, 10, 99])
        self.assertEqual(race.checkpoints, [30.0, 70.0, 100.0])
        race.start(0, {"a": (0, 0, 0), "b": (0, 0, 0)})
        evs = drive(race, 0, 2000, {"a": lambda t: (min(t / 10.0, 120.0), 0, 0), "b": lambda t: (t / 40.0, 0, 0)})
        self.assertEqual([(e.kind, e.checkpoint) for e in evs if e.racer == "a"],
                         [("checkpoint", 0), ("checkpoint", 1), ("checkpoint", 2), ("lap", None), ("finish", None)])
        self.assertEqual(race.standings(), ["a", "b"])
        race.dnf("b")
        self.assertTrue(race.complete)
        self.assertEqual(race.standings(), ["a", "b"])
        self.assertIsNone(race.racers["b"].place)

    def test_dnf_goes_last_and_gets_no_events(self):
        race = RaceProgress(self.route, ["a", "b"], laps=1)
        race.start(0, {"a": (0, 0, 0), "b": (0, 0, 0)})
        race.dnf("a")
        evs = drive(race, 0, 4500, {"a": on_square(100.0), "b": on_square(50.0)})
        self.assertFalse([e for e in evs if e.racer == "a"])
        self.assertEqual(race.standings(), ["b", "a"])

    def test_bad_arguments(self):
        with self.assertRaises(ValueError):
            RaceProgress(Route(line(3)), ["a"], laps=2)
        with self.assertRaises(ValueError):
            RaceProgress(self.route, ["a", "a"])
        with self.assertRaises(ValueError):
            RaceProgress(self.route, ["a"], laps=0)
        with self.assertRaises(RuntimeError):
            RaceProgress(self.route, ["a"]).update(0, {})


# ------------------------------------------------------------------------------------------------ wrappers on the mock
class TestWrappers(unittest.TestCase):
    def setUp(self):
        self.rt = runtime.use_mock(quiet=True)
        self.sched = script.reset()
        self.mock = self.rt.backend

    def run_script(self, fn, ms=2000):
        self.sched.add("t", fn)
        scenario.drive(self.sched, self.mock, ms)
        self.assertEqual([s.error for s in self.sched.scripts if s.error], [])

    def slots_of(self, name):
        h = NAME_TO_HASH[name]
        return [s for hh, s in self.mock.calls if hh == h]

    def test_recording_load_read_and_remove(self):
        out = {}

        def body():
            rec = route.Recording("g6_mock_race_sprint")
            out["before"] = (rec.is_loaded, rec.point_count(), rec.point(0), rec.closest((0, 0, 0)),
                             rec.distance_along(5))
            out["ok"] = yield from rec.load(1000)
            out["n"] = rec.point_count()
            out["p3"] = rec.point(3)
            out["past"] = rec.point(30)
            out["neg"] = rec.point(-1)
            out["closest"] = rec.closest((-1000.0, -1956.0, 15.0))
            out["window"] = rec.closest((-1000.0, -1956.0, 15.0), 10, 12)
            out["none"] = rec.closest((-1000.0, -1956.0, 15.0), 30, -1)
            out["dist"] = rec.distance_along(4)
            out["pts"] = len(rec.points())
            rec.remove()
            out["after"] = rec.is_loaded
            missing = route.Recording(0x12345678)
            out["missing"] = (yield from missing.load(200))

        self.run_script(body)
        self.assertEqual(out["before"], (False, None, None, None, 0.0))
        self.assertTrue(out["ok"])
        self.assertEqual(out["n"], 30)
        self.assertEqual(out["p3"], Vector3(-1000.0, -1960.0, 15.0))
        self.assertIsNone(out["past"])
        self.assertIsNone(out["neg"])
        self.assertEqual(out["closest"], 3)
        self.assertEqual(out["window"], 10)
        self.assertIsNone(out["none"])
        self.assertAlmostEqual(out["dist"], 40.0)
        self.assertEqual(out["pts"], 30)
        self.assertFalse(out["after"])
        self.assertFalse(out["missing"])
        # closest passes start and end in slots 4 and 5 (32-bit reads; -1 travels as all ones)
        s = self.slots_of("TASK.WAYPOINT_RECORDING_GET_CLOSEST_WAYPOINT")[-1]
        self.assertEqual(len(s), 6)
        self.assertEqual((s[4] & 0xFFFFFFFF, s[5] & 0xFFFFFFFF), (30, 0xFFFFFFFF))

    def test_follow_recording_slot_layout(self):
        ped, veh = registry.ped(0xA101), registry.vehicle(0xA111)
        ai.follow_recording(ped, veh, MOCK_ROUTE_LOOP, start_index=-1)
        s = self.slots_of("TASK.TASK_VEHICLE_FOLLOW_WAYPOINT_RECORDING")[-1]
        self.assertEqual(len(s), 24)
        self.assertEqual(s[0:4], [0x2101, 0, 0x2111, 0])
        self.assertEqual(s[4], MOCK_ROUTE_LOOP)
        self.assertEqual(s[5], 0x2204)
        self.assertEqual(s[6] & 0xFFFFFFFF, 0xFFFFFFFF)       # start -1
        self.assertEqual(s[7], 2)                             # flags |= 2 for start -1
        self.assertEqual(s[8] & 0xFFFFFFFF, 0xFFFFFFFF)
        self.assertEqual(s[9], f2u(-1.0))
        self.assertEqual(s[10], 0)
        self.assertEqual(s[11], f2u(2.0))
        self.assertEqual(s[12:15], [0, 0, 0])
        self.assertEqual(s[15] & 0xFFFFFFFF, 0xFFFFFFFF)
        self.assertEqual(s[16:19], [0, 0, 0])
        self.assertEqual(s[19], 30)
        self.assertEqual(s[20:23], [0, 0, 0])
        self.assertEqual(s[23], f2u(-1.0))
        # the mock refused it: the ped is not in the car and the recording is not loaded
        self.assertIn("drive task refused 0x2111: follow 0x6967e5ec", [m for _, _, m in self.mock.logs])

    def test_drive_to_coord_slot_layout_and_motion(self):
        out = {}

        def body():
            ped, veh = registry.ped(0xA102), registry.vehicle(0xA112)
            veh.position = (0.0, 0.0, 15.0)
            ped.put_into(veh)
            ai.drive_to_coord(ped, veh, (0.0, 100.0, 15.0), 20.0, stop_range=2.0)
            yield wait(1000)
            out["mid"] = veh.position
            out["speed"] = veh.speed
            out["heading"] = veh.heading
            yield wait(5000)
            out["end"] = veh.position
            out["after"] = veh.speed

        self.run_script(body, 7000)
        s = self.slots_of("TASK.TASK_VEHICLE_DRIVE_TO_COORD")[-1]
        self.assertEqual(len(s), 12)
        self.assertEqual(s[6], f2u(20.0))
        self.assertEqual(s[7:10], [0, 0, 0])
        self.assertEqual((s[10], s[11]), (f2u(2.0), f2u(-1.0)))
        self.assertAlmostEqual(out["mid"].y, 20.16, places=3)  # 63 ticks of 16 ms at 20 m/s
        self.assertAlmostEqual(out["speed"], 20.0, places=4)
        self.assertEqual(out["heading"], 0.0)
        self.assertTrue(98.0 <= out["end"].y <= 100.0)  # the task ends within its 2 m stop range
        self.assertEqual(out["after"], 0.0)

    def test_playback_speed_progress_pause_and_clear(self):
        out = {}

        def body():
            rec = route.Recording(MOCK_ROUTE_SPRINT)
            yield from rec.load(500)
            ped, veh = registry.ped(0xA103), registry.vehicle(0xA113)
            veh.position = rec.point(0)
            ped.put_into(veh)
            ai.follow_recording(ped, veh, rec.hash, start_index=0)
            ai.override_playback_speed(veh, 50.0)
            yield wait(1008)
            out["p1"] = ai.playback_progress(veh)
            ai.pause_playback(veh)
            y = veh.position.y
            yield wait(496)
            out["paused_moved"] = veh.position.y - y
            ai.resume_playback(veh)
            ai.use_default_playback_speed(veh)
            ai.set_cruise_speed(ped, 10.0)
            y = veh.position.y
            yield wait(1008)
            out["cruise"] = veh.position.y - y
            ai.clear_vehicle_tasks(veh)
            out["cleared"] = (ai.playback_progress(veh), veh.speed)

        self.run_script(body, 4000)
        self.assertEqual(out["p1"], 5)                      # 50 m/s for ~1 s: point 5 at 50 m
        self.assertEqual(out["paused_moved"], 0.0)
        self.assertAlmostEqual(out["cruise"], 10.08, places=3)  # 63 ticks of 16 ms at 10 m/s
        self.assertEqual(out["cleared"], (-1, 0.0))

    def test_cruise_speed_without_a_task_does_nothing(self):
        ai.set_cruise_speed(registry.ped(0xA101), 5.0)
        self.assertEqual(self.mock.race.cruise, {})

    def test_racer_setup_values(self):
        ai.racer_setup(registry.ped(0xA101))
        self.assertEqual(self.mock.race.driver[0x2101], (1.0, 1.0, 1.0))
        self.assertEqual(self.mock.race.styles[0x2101], 0xAB00)

    def test_wander_records_the_task(self):
        ped, veh = registry.ped(0xA101), registry.vehicle(0xA111)
        ped.put_into(veh)
        ai.wander(ped, veh, 50.0)
        s = self.slots_of("TASK.TASK_VEHICLE_DRIVE_WANDER")[-1]
        self.assertEqual(s[4:7], [f2u(50.0), 0x00100017, 0])
        self.assertEqual(self.mock.race.tasks[0x2111].kind, "wander")

    def test_blip(self):
        b = blip.Blip.for_coords("g6_mock_blip_style", (1.0, 2.0, 3.0))
        self.assertTrue(b and b.exists)
        self.assertEqual(b.position, Vector3(1.0, 2.0, 3.0))
        b.position = (4.0, 5.0, 6.0)
        self.assertEqual(b.position, Vector3(4.0, 5.0, 6.0))
        b.set_sprite(0x1234)
        self.assertTrue(b.add_modifier("x"))
        self.assertFalse(blip.Blip(99).exists)
        self.assertFalse(blip.Blip(0).exists)
        bid = b.id
        self.assertTrue(b.remove())  # J: the id goes in through the pointer, 0 comes back
        self.assertEqual(b.id, 0)
        self.assertNotIn(bid, self.mock.race.blips)
        self.assertNotEqual(self.slots_of("MAP.REMOVE_BLIP")[-1][0], 0)  # one pointer slot
        self.assertFalse(b.remove())  # already 0: not passed again
        self.assertEqual(len(self.slots_of("MAP.REMOVE_BLIP")), 1)
        gone = blip.Blip(99)
        self.assertFalse(gone.remove())  # unknown id: the mock leaves it, like a failed remove in the game
        self.assertEqual(gone.id, 99)


# ------------------------------------------------------------------------------------------------ status opt-in
class StrictMock(MockBackend):
    accepts_unverified = False


class TestStatusOptIn(unittest.TestCase):
    def setUp(self):
        self.rt = runtime.use(StrictMock(quiet=True))
        self.sched = script.reset()

    def test_observed_native_refused_until_the_mod_opts_in(self):
        rec = route.Recording(MOCK_ROUTE_LOOP)
        with self.assertRaises(NativeError):
            rec.request()
        m = Mod("racer")
        self.assertEqual(m.allow_observed(route.NATIVES), len(route.NATIVES))
        rec.request()  # allowed now
        with self.assertRaises(NativeError):  # a native the mod did not list
            ai.clear_vehicle_tasks(registry.vehicle(0xA111))
        self.assertIn(("INFO", "racer", f"observed natives allowed for this mod: {len(route.NATIVES)}"),
                      self.rt.backend.logs)

    def test_grant_ends_after_the_mod_stop_cleanup(self):
        m = Mod("racer")
        m.allow_observed(route.NATIVES)
        seen = []

        @m.on_stop
        def cleanup():
            route.Recording(MOCK_ROUTE_LOOP).remove()  # still allowed during cleanup
            seen.append("cleaned")

        self.assertEqual(m.stop(), [])
        self.assertEqual(seen, ["cleaned"])
        self.assertEqual(self.rt.observed_grants, {})
        with self.assertRaises(NativeError):
            route.Recording(MOCK_ROUTE_LOOP).request()

    def test_unknown_and_unverified_natives_are_refused(self):
        m = Mod("racer")
        with self.assertRaises(ValueError):
            m.allow_observed("TASK.NO_SUCH_NATIVE")
        with self.assertRaises(ValueError):
            m.allow_observed(0x1234)
        unverified = next(f"{ns}.{nm}" for h, (ns, nm, _s, st) in BY_HASH.items() if st == "unverified")
        with self.assertRaises(ValueError):
            m.allow_observed(route.NATIVES, unverified)
        self.assertEqual(self.rt.observed_grants, {})  # nothing granted on a refusal

    def test_global_policy_unchanged(self):
        Mod("racer").allow_observed(route.NATIVES)
        self.assertFalse(self.rt.allow_unverified)

    def test_every_module_list_names_observed_natives(self):
        for mod in (route, ai, blip):
            for name in mod.NATIVES:
                self.assertIn(name, NAME_TO_HASH, name)
                self.assertEqual(BY_HASH[NAME_TO_HASH[name]][3], "observed", name)


# ------------------------------------------------------------------------------------------------ Luau lists
class TestLuauNativeLists(unittest.TestCase):
    """The Luau modules list the same natives by hash (Luau has no name table)."""

    def test_lists_match(self):
        lib = os.path.join(SDK, "luau", "lib")
        for mod, fname in ((route, "route.luau"), (ai, "ai.luau"), (blip, "blip.luau")):
            with open(os.path.join(lib, fname), encoding="utf-8") as f:
                src = f.read()
            block = re.search(r"NATIVES = table\.freeze\(\{(.*?)\}\)", src, re.S)
            self.assertIsNotNone(block, fname)
            pairs = re.findall(r'\["([A-Z_.0-9]+)"\] = "([0-9A-F]{16})"', block.group(1))
            self.assertEqual(sorted(n for n, _ in pairs), sorted(mod.NATIVES), fname)
            for name, hx in pairs:
                self.assertEqual(int(hx, 16), NAME_TO_HASH[name], f"{fname}: {name}")


# ------------------------------------------------------------------------------------------------ the example
class TestStreetRaceExample(unittest.TestCase):
    def run_example(self, backend):
        rt = runtime.use(backend)
        sched = script.reset()
        runpy.run_path(os.path.join(EXAMPLES, "street_race.py"), run_name="__gta6mod__")
        scenario.drive(sched, rt.backend, 40000, [scenario.parse("press", "INPUT_CONTEXT@496")])
        self.assertEqual([s.error for s in sched.scripts if s.error], [])
        return rt, [f"[{lvl}] {src}: {msg}" for lvl, src, msg in rt.backend.logs if src == "street_race"]

    def test_log_matches_the_golden_file(self):
        _, logs = self.run_example(MockBackend(quiet=True))
        with open(os.path.join(SDK, "tests", "race", "street_race.log.txt"), encoding="utf-8") as f:
            self.assertEqual(logs, f.read().splitlines())

    def test_runs_on_the_opt_in_alone(self):
        rt, logs = self.run_example(StrictMock(quiet=True))
        self.assertIn("[INFO] street_race: standings: ai3, ai2, ai1, you", logs)
        script.shutdown()
        self.assertEqual(rt.observed_grants, {})
        self.assertEqual(rt.backend.race.tasks, {})
        self.assertEqual(rt.backend.race.blips, {})  # the race removed its checkpoint blip (REMOVE_BLIP, 'J')
        self.assertIn(("INFO", "mock", "blip 1 removed"), [(l, s, m) for l, s, m in rt.backend.logs])

    def test_stop_event_in_the_middle_of_a_race(self):
        rt = runtime.use(StrictMock(quiet=True))
        sched = script.reset()
        runpy.run_path(os.path.join(EXAMPLES, "street_race.py"), run_name="__gta6mod__")
        scenario.drive(sched, rt.backend, 8000, [scenario.parse("press", "INPUT_CONTEXT@496")])
        self.assertEqual(len(rt.backend.race.tasks), 3)
        self.assertEqual(len(rt.backend.race.blips), 1)
        self.assertEqual(script.shutdown(), [])  # the cleanup still has the grant, then the grant ends
        self.assertEqual(rt.backend.race.tasks, {})
        self.assertEqual(rt.backend.race.blips, {})
        self.assertEqual(rt.backend.race.loading, {})
        self.assertEqual(rt.observed_grants, {})
        self.assertFalse([s for s in sched.scripts if s.error])

    @unittest.skipUnless(os.path.isfile(os.path.join(SDK, "build", "luau", "g6_luau_runner.exe")),
                         "the Luau runner is not built (sdk/luau/build.cmd)")
    def test_luau_twin_logs_the_same_lines(self):
        import subprocess
        out = subprocess.run([os.path.join(SDK, "build", "luau", "g6_luau_runner.exe"), os.path.join(SDK, "luau", "lib"),
                              os.path.join(SDK, "luau", "examples", "street_race", "init.luau"), "40000",
                              "--press", "INPUT_CONTEXT@496", "--strict-status", "--expect-clean"],
                             capture_output=True, text=True, timeout=120)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        lines = [ln for ln in out.stderr.splitlines() if re.match(r"\[\w+\] street_race: ", ln)]  # the log stream
        with open(os.path.join(SDK, "tests", "race", "street_race.log.txt"), encoding="utf-8") as f:
            self.assertEqual(lines, f.read().splitlines())


if __name__ == "__main__":
    unittest.main()
