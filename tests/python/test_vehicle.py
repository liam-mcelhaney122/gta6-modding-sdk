"""Vehicle state and drivetrain (API 0.6, sdk/docs/vehicle.md): the pure-Python mock car and its rules, the script
layer's holds (refresh, release, Mod.stop, vehicle change), vibrate, the example mod, the ctypes mirrors against
gta6mod_mock.dll, and parity of the Python car (vehicle_sim.py) with the C car (g6_vehicle_sim.h) tick by tick."""
import ctypes
import os
import runpy
import sys
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import runtime, scenario, script, vehicle  # noqa: E402
from gta6mod import vehicle_sim as sim  # noqa: E402
from gta6mod.game import Mod, Seat, player, vibrate  # noqa: E402
from gta6mod.runtime.embedded import EmbeddedBackend  # noqa: E402
from gta6mod.vehicle import (ALL, CLUTCH, ENGINE, GEAR, REVERSE_CLAMP, THROTTLE, E_INVALID_ARG,  # noqa: E402
                             E_NOT_IMPLEMENTED, OK, HookState, Targets, Why)

EXAMPLES = os.path.join(SDK, "examples", "python")
MOCK_DLLS = [os.path.join(SDK, "build", "gta6mod_mock.dll"), os.path.join(SDK, "build", "luau", "gta6mod_mock.dll")]
MOCK_DLL = max((p for p in MOCK_DLLS if os.path.exists(p)), key=os.path.getmtime, default=None)
DT = vehicle.drivetrain


def mock_has_vehicle(path) -> bool:
    if not path:
        return False
    try:
        return hasattr(ctypes.CDLL(path), "g6_mock_vehicle_seat")
    except OSError:
        return False


def fresh():
    rt = runtime.use_mock(quiet=True)
    return rt, script.reset()


def ticks(sched, backend, n, each=None):
    for _ in range(n):
        if each:
            each()
        sched.tick()
        backend.step(16)


class TestVehicleState(unittest.TestCase):
    def test_seats_pause_and_aircraft(self):
        rt, sched = fresh()
        b = rt.backend
        s = vehicle.state()
        self.assertEqual((s.bound, s.in_play, s.seat, s.vehicle_id, s.why), (True, True, Seat.NONE, 0, Why.ON_FOOT))
        self.assertTrue(vehicle.available())
        b.vehicle_event("passenger")
        s = vehicle.state()
        self.assertEqual((s.seat, s.why), (Seat.PASSENGER, Why.OK))
        car = s.vehicle_id
        self.assertNotEqual(car, 0)
        self.assertEqual(player.vehicle_state(), s)
        b.vehicle_event("driver")
        self.assertEqual((vehicle.seat(), vehicle.player_vehicle_id()), (Seat.DRIVER, car))  # same car, other seat
        self.assertEqual(player.vehicle().handle, b.scenario_car)  # the native view agrees
        b.pause_event(True)
        s = vehicle.state()
        self.assertEqual((s.in_play, s.seat, s.why, s.vehicle_id), (False, Seat.NONE, Why.GAME_PAUSED, car))
        b.pause_event(False)
        b.vehicle_event("pilot")
        s = vehicle.state()
        self.assertEqual((s.seat, s.aircraft, s.vehicle_type), (Seat.AIRCRAFT_PILOT, True, 5))
        self.assertTrue(vehicle.is_aircraft(s.vehicle_id))
        self.assertFalse(vehicle.is_aircraft(car))
        b.vehicle_event("exit")
        self.assertEqual((vehicle.seat(), vehicle.player_vehicle_id(), vehicle.state().why), (Seat.NONE, 0, Why.ON_FOOT))
        self.assertFalse(vehicle.cinematic_camera_active())

    def test_set_into_vehicle_native_feeds_the_seat(self):
        rt, sched = fresh()
        b = rt.backend
        from gta6mod.game import Vehicle
        from gta6mod.types import Vector3
        out = {}

        def spawner():
            veh = yield from Vehicle.spawn("adder", Vector3(0.0, 0.0, 0.0))
            player.ped().put_into(veh)
            out["veh"] = veh
        sched.add("spawner", spawner)
        ticks(sched, b, 10)
        self.assertEqual(vehicle.seat(), Seat.DRIVER)
        self.assertIsNotNone(out["veh"].drivetrain.read())
        player.ped().put_into(out["veh"], 0)  # another seat
        self.assertEqual(vehicle.seat(), Seat.PASSENGER)

    def test_no_vehicle_layer(self):
        rt, sched = fresh()
        rt.backend.vehicle = None  # a runtime older than API 0.6
        self.assertFalse(vehicle.available())
        self.assertFalse(DT.available())
        with self.assertRaises(vehicle.VehicleError):
            vehicle.state()


class TestDrivetrainRules(unittest.TestCase):
    """The runtime's rules as the mock applies them (tests/c/vehicle_check.c runs the same against the C mock)."""

    def setUp(self):
        self.rt, self.sched = fresh()
        self.b = self.rt.backend

    def hold(self, n, **kw):
        ticks(self.sched, self.b, n, lambda: DT.targets(**kw))
        return DT.last_status

    def test_driver_only_and_refusals(self):
        self.assertIsNone(DT.read())
        self.assertEqual(DT.last_status, E_INVALID_ARG)
        self.assertFalse(DT.set_gear(2))
        self.b.vehicle_event("passenger")
        self.assertIsNone(DT.read())
        self.b.vehicle_event("driver")
        r = DT.read()
        self.assertEqual((r.gear, r.target_gear, r.gear_count, r.forward_gears, r.reverse_index), (1, 1, 7, 6, 0))
        self.assertEqual(r.engine_rad_s, r.idle_rad_s)
        self.assertEqual(r.uncertain, 0x7F)
        self.assertIsNone(DT.read(vehicle=5))  # handles: no resolver
        for bad in (dict(set=0x80), dict(set=GEAR, gear=0), dict(set=GEAR, gear=7), dict(set=CLUTCH, clutch=float("nan")),
                    dict(set=REVERSE_CLAMP, reverse_clamp=3), dict(set=ENGINE, engine_mode=0, engine_rad_s=0.0),
                    dict(set=ENGINE, engine_mode=2), dict(set=0x40, shift_time_s=0.0), dict(set=0x08, limiter_rad_s=-1.0)):
            self.assertFalse(DT.targets(**bad), bad)
            self.assertEqual(DT.last_status, E_INVALID_ARG)
        self.assertTrue(DT.targets(clear=ALL))  # clear only
        self.assertTrue(DT.set_gear(-1))
        self.assertTrue(DT.clear())
        st = DT.status()
        self.assertEqual((st.available, st.hooks, st.reason), (True, HookState.LIVE, ""))

    def test_gear_pin_lapse_and_restore(self):
        self.b.vehicle_event("driver")
        self.b.set_pedal(1.0)
        ticks(self.sched, self.b, 250)
        self.assertGreaterEqual(DT.read().gear, 2)
        self.assertEqual(self.hold(188, set=GEAR, gear=2), OK)
        r = DT.read()
        self.assertEqual((r.gear, r.target_gear, r.min_gear_index, r.max_gear_index), (2, 2, 2, 2))
        self.assertTrue(r.live_targets & GEAR)
        st = DT.status()
        self.assertGreater(st.upshift_blocked, 0)
        self.assertEqual(st.live_vehicles, 1)
        ticks(self.sched, self.b, 17)  # past the 250 ms lapse
        r = DT.read()
        self.assertEqual((r.live_targets, r.min_gear_index, r.max_gear_index), (0, 0, 6))
        self.assertEqual(DT.status().live_vehicles, 0)

    def test_shift_needs_the_clutch_exactly_open(self):
        self.b.vehicle_event("driver")
        self.b.set_pedal(1.0)
        ticks(self.sched, self.b, 120)
        g = DT.read().gear
        self.hold(63, set=GEAR | CLUTCH, gear=g + 1, clutch=0.01)
        r = DT.read()
        self.assertEqual((r.gear, r.target_gear, r.shifting), (g, g + 1, True))
        self.hold(25, set=GEAR | CLUTCH, gear=g + 1, clutch=0.0)
        r = DT.read()
        self.assertEqual((r.gear, r.shifting, r.clutch_engagement), (g + 1, False, 0.0))
        self.b.vehicle.clutch_mode(0)  # a rigid-clutch car: the clutch target forces mode 1, the lapse restores 0
        self.hold(3, set=CLUTCH, clutch=0.0)
        self.assertEqual(DT.read().clutch_mode, 1)
        ticks(self.sched, self.b, 20)
        self.assertEqual(DT.read().clutch_mode, 0)

    def test_engine_target_only_with_the_clutch_open(self):
        self.b.vehicle_event("driver")
        self.b.set_pedal(1.0)
        ticks(self.sched, self.b, 200)
        self.hold(5, set=ENGINE, engine_rad_s=90.0)
        self.assertGreater(abs(DT.read().engine_rad_s - 90.0), 1.0)
        self.hold(5, set=ENGINE | CLUTCH, engine_rad_s=90.0, clutch=0.0)
        self.assertAlmostEqual(DT.read().engine_rad_s, 90.0, places=3)
        self.hold(40, set=THROTTLE | CLUTCH, clear=ENGINE, throttle_value=1.0, clutch=0.0)  # a blip: free revving
        r = DT.read()
        self.assertGreater(r.engine_rad_s, 0.9 * r.rev_limit_rad_s)
        self.assertTrue(DT.match_gear(2))

    def test_reverse_clamp(self):
        self.b.vehicle_event("driver")
        self.b.set_pedal(-0.6)
        self.hold(60, set=GEAR, gear=1)
        self.assertGreater(self.b.vehicle.speed(), 0.5)  # the engine uses |throttle|: creeps forward in 1st
        self.b.vehicle.seat_event(1, 0x9999, False)  # a new car at rest
        self.assertEqual(DT.status().lost_restores, 1)
        self.hold(60, set=GEAR | REVERSE_CLAMP, gear=1, reverse_clamp=1)
        self.assertLess(abs(self.b.vehicle.speed()), 0.01)

    def test_pause_lapses_and_restores(self):
        self.b.vehicle_event("driver")
        self.hold(10, set=GEAR, gear=3)
        self.b.pause_event(True)
        self.assertFalse(DT.set_gear(3))
        v0 = self.b.vehicle.speed()
        ticks(self.sched, self.b, 30)
        self.assertEqual(self.b.vehicle.speed(), v0)
        self.b.pause_event(False)
        ticks(self.sched, self.b, 1)
        r = DT.read()
        self.assertEqual((r.live_targets, r.min_gear_index, r.max_gear_index), (0, 0, 6))

    def test_unavailable(self):
        self.b.vehicle_event("driver")
        self.b.vehicle.enable(False)
        self.assertIsNone(DT.read())
        self.assertEqual(DT.last_status, E_NOT_IMPLEMENTED)
        self.assertFalse(DT.set_gear(1))
        self.assertFalse(DT.available())
        st = DT.status()
        self.assertFalse(st.available)
        self.assertIn("enable=0", st.reason)


class TestHolds(unittest.TestCase):
    def setUp(self):
        self.rt, self.sched = fresh()
        self.b = self.rt.backend
        self.b.vehicle_event("driver")

    def test_held_targets_are_refreshed_until_released(self):
        h = player.drivetrain()
        self.assertIs(h, player.drivetrain())
        self.assertTrue(h.set_gear(2))
        self.assertTrue(h.set_clutch(0.0))
        self.assertEqual(h.held, {"gear", "clutch"})
        ticks(self.sched, self.b, 60)  # nobody calls the setters again: the script layer refreshes them
        r = h.read()
        self.assertEqual(r.live_targets, GEAR | CLUTCH)
        self.assertEqual(r.gear, 2)
        h.release("clutch")
        self.assertEqual(h.read().live_targets, GEAR)  # dropped at once
        h.release()
        self.assertFalse(h.active)
        ticks(self.sched, self.b, 2)
        self.assertEqual(DT.status().live_vehicles, 0)

    def test_mod_stop_releases(self):
        m = Mod("t")
        h = m.drivetrain()
        h.set_gear(3)
        h.set_throttle(0.4)
        ticks(self.sched, self.b, 5)
        self.assertEqual(h.read().live_targets, GEAR | THROTTLE)
        m.stop()
        self.assertFalse(h.active)
        self.assertEqual(DT.read().live_targets, 0)

    def test_host_stop_releases(self):
        h = player.drivetrain()
        h.set_gear(2)
        ticks(self.sched, self.b, 3)
        self.sched.stop()
        self.assertFalse(h.active)
        self.assertEqual(DT.read().live_targets, 0)

    def test_follows_one_vehicle(self):
        h = player.drivetrain()
        h.set_gear(2)
        ticks(self.sched, self.b, 3)
        self.b.vehicle_event("passenger")  # same car: held, refresh refused, the runtime lets the target lapse
        ticks(self.sched, self.b, 20)
        self.assertTrue(h.active)
        self.assertEqual(h.last_status, E_INVALID_ARG)
        self.b.vehicle_event("driver")
        ticks(self.sched, self.b, 2)
        self.assertEqual(h.read().live_targets, GEAR)
        self.b.vehicle_event("exit")
        ticks(self.sched, self.b, 1)
        self.assertFalse(h.active)
        self.assertEqual(h.lost, "the player left the vehicle")
        self.b.vehicle_event("driver")
        ticks(self.sched, self.b, 30)
        self.assertEqual(DT.read().live_targets, 0)  # not carried into the car again by itself

    def test_vehicle_drivetrain_needs_that_vehicle(self):
        veh = player.vehicle()
        h = veh.drivetrain
        self.assertIs(h, veh.drivetrain)
        self.assertTrue(h.set_gear(2))
        from gta6mod.game import Vehicle
        other = Vehicle(veh.handle + 1000)
        self.assertIsNone(other.drivetrain.read())
        self.assertFalse(other.drivetrain.set_gear(3))
        h.release()

    def test_vibrate(self):
        vibrate(120, 0.5)
        vibrate(80, 2.0, pad=1)
        lines = [msg for _, src, msg in self.b.logs if src == "mock"]
        self.assertIn("control shake 0 120 ms frequency 128", lines)
        self.assertIn("control shake 1 80 ms frequency 255", lines)


PROBE_LINES = [
    "[INFO] dtprobe: waiting: on foot",
    "[INFO] dtprobe: waiting: passenger",
    "[INFO] dtprobe: driving: gear 1, 802 rpm (idle 802, limit 6494), 6 forward gears",
    "[INFO] mock: control shake 0 120 ms frequency 128",
    "[INFO] dtprobe: holding gear 2 for 3000 ms",
    "[INFO] dtprobe: clutch open",
    "[INFO] dtprobe: probe done",
]


class TestProbeExample(unittest.TestCase):
    def run_probe(self, ms, **events):
        rt, sched = fresh()
        evs = [scenario.parse(k, s) for k, specs in events.items() for s in specs]
        runpy.run_path(os.path.join(EXAMPLES, "drivetrain_probe.py"), run_name="__gta6mod__")
        scenario.drive(sched, rt.backend, ms, evs)
        self.assertEqual([s.name for s in sched.scripts if s.error], [])
        return rt.backend, sched, [f"[{lvl}] {src}: {msg}" for lvl, src, msg in rt.backend.logs]

    def test_example(self):
        # the same scenario and lines as the Luau twin (luau/build.cmd, CMakeLists.txt)
        b, sched, logs = self.run_probe(7000, vehicle=["passenger@496", "driver@1008", "exit@6496"], pedal=["0.5@1008"])
        for line in PROBE_LINES:
            self.assertIn(line, logs)
        it = iter(logs)
        self.assertTrue(all(any(x == line for x in it) for line in PROBE_LINES), "order")
        self.assertEqual(logs[-1], "[INFO] dtprobe: waiting: on foot")
        self.assertTrue(any(x.startswith("[INFO] dtprobe: gear 2 released: in gear 2,") for x in logs))
        self.assertTrue(any(x.startswith("[INFO] dtprobe: revved to ") for x in logs))
        st = vehicle.drivetrain.status()
        self.assertGreater(st.applied_gear, 0)
        self.assertGreater(st.applied_clutch, 0)
        self.assertGreater(st.applied_throttle, 0)
        self.assertEqual(st.live_vehicles, 0)  # everything released

    def test_does_nothing_on_foot_or_as_a_passenger(self):
        b, sched, logs = self.run_probe(3000, vehicle=["passenger@496", "pilot@1504"])
        self.assertIn("[INFO] dtprobe: waiting: passenger", logs)
        self.assertIn("[INFO] dtprobe: waiting: aircraft pilot", logs)
        st = vehicle.drivetrain.status()
        self.assertEqual((st.hooks, st.applied_gear, st.applied_clutch, st.prestep_calls), (HookState.OFF, 0, 0, 0))

    def test_unavailable(self):
        rt, sched = fresh()
        rt.backend.vehicle.enable(False)
        runpy.run_path(os.path.join(EXAMPLES, "drivetrain_probe.py"), run_name="__gta6mod__")
        scenario.drive(sched, rt.backend, 1000, [scenario.parse("vehicle", "driver@96")])
        logs = [m for _, src, m in rt.backend.logs if src == "dtprobe"]
        self.assertTrue(any(x.startswith("drivetrain unavailable: disabled: [drivetrain] enable=0") for x in logs), logs)


class TestScenario(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(scenario.parse("vehicle", "driver@496").value, "driver")
        self.assertEqual(scenario.parse("pause", "1@16").value, True)
        self.assertEqual(scenario.parse("pedal", "-0.5@32").value, -0.5)
        for kind, spec in (("vehicle", "boat@1"), ("pedal", "2@1"), ("pause", "x@1"), ("pedal", "0.5")):
            with self.assertRaises(ValueError):
                scenario.parse(kind, spec)


class TestEmbedded(unittest.TestCase):
    def test_older_g6_has_no_vehicle_layer(self):
        from gta6mod.runtime.mock import MockBackend

        class G6:
            def __init__(self):
                self.mock = MockBackend(quiet=True)

            def build_info(self):
                return 0, "1.0.2.1", "mock", "0" * 64, 0, 0

            def ui_proc(self, name):
                return 0
        self.assertIsNone(EmbeddedBackend(G6()).vehicle)


@unittest.skipUnless(mock_has_vehicle(MOCK_DLL), "build an API 0.6 gta6mod_mock.dll first (sdk/luau/build.cmd)")
class TestCMock(unittest.TestCase):
    def test_struct_sizes(self):
        from gta6mod.vehicle import G6DrivetrainApi, G6DtReading, G6DtStatus, G6DtTargets, G6VehicleState, G6VehicleStateApi
        self.assertEqual([ctypes.sizeof(t) for t in (G6VehicleState, G6DtReading, G6DtTargets, G6DtStatus)], [32, 180, 72, 320])
        self.assertEqual(ctypes.sizeof(G6VehicleStateApi), 8 + 6 * 8)
        self.assertEqual(ctypes.sizeof(G6DrivetrainApi), 8 + 4 * 8)

    def test_tables_match_the_header(self):
        from gta6mod.runtime.cabi import CAbiBackend, G6HostApi
        b = CAbiBackend(MOCK_DLL)
        self.assertEqual(b.api.size, ctypes.sizeof(G6HostApi))
        self.assertGreaterEqual(b.api.version_minor, 6)
        self.assertIsNotNone(b.vehicle)
        self.assertEqual(b.vehicle.vs.size, ctypes.sizeof(vehicle.G6VehicleStateApi))
        self.assertEqual(b.vehicle.dt.size, ctypes.sizeof(vehicle.G6DrivetrainApi))

    def test_embedded_binds_the_addresses(self):
        from gta6mod.runtime.cabi import CAbiBackend
        c = CAbiBackend(MOCK_DLL)
        vs = ctypes.addressof(c.vehicle.vs)
        dt = ctypes.addressof(c.vehicle.dt)

        class G6:
            def build_info(self):
                return 0, "1.0.2.1", "mock", "0" * 64, 0, 0

            def ui_proc(self, name):
                return 0

            def vehicle_state_api(self):
                return vs

            def drivetrain_api(self):
                return dt
        e = EmbeddedBackend(G6())
        self.assertIsNotNone(e.vehicle)
        c.dll.g6_mock_vehicle_reset()
        self.assertEqual(e.vehicle.state().why, Why.ON_FOOT)
        self.assertTrue(e.vehicle.dt_status().available)

    def trace(self, rt):
        """One scenario: drive, pin gears, clutch kicks, a blip, engine targets, the reverse clamp, a pause, a new car."""
        sched = script.reset()
        b = rt.backend
        if hasattr(b, "vehicle_reset"):
            b.vehicle_reset()
            # gta6mod_mock.dll is one per process: scripts that earlier tests registered stay in it, and their ctypes
            # callbacks may be freed by now (g6_mock_step would call them). Script ids are slot + 1 (1..64).
            for sid in range(1, 65):
                b.api.script_unregister(sid)
        rows = []
        plan = {0: ("vehicle", "driver"), 16: ("pedal", 1.0), 3200: ("pedal", 0.3), 4800: ("pause", True),
                5104: ("pause", False), 6400: ("pedal", -0.6), 7600: ("vehicle", "passenger"), 7808: ("vehicle", "driver")}
        t = 0
        while t < 9000:
            ev = plan.get(t)
            if ev:
                kind, v = ev
                {"vehicle": b.vehicle_event, "pedal": b.set_pedal, "pause": b.pause_event}[kind](v)
            if 800 <= t < 2400:
                DT.targets(set=GEAR | CLUTCH, gear=2 if t < 1600 else 3, clutch=0.0 if 1500 <= t < 1800 else 1.0)
            elif 2400 <= t < 3000:
                DT.targets(set=THROTTLE | CLUTCH | ENGINE, throttle_value=1.0, clutch=0.0, engine_mode=1,
                           engine_match_gear=2, engine_offset_rad_s=5.0)
            elif 3000 <= t < 4000:
                DT.targets(set=THROTTLE | 0x08 | 0x40, throttle_mode=1, throttle_value=0.8, throttle_min=0.0,
                           limiter_rad_s=500.0, limiter_band_rad_s=30.0, shift_time_s=0.1, lapse_ms=100)
            elif 6400 <= t < 7400:
                DT.targets(set=GEAR | REVERSE_CLAMP, gear=1 if t < 6900 else -1, reverse_clamp=1)
            sched.tick()
            b.step(16)
            t += 16
            r = DT.read()
            rows.append((t, DT.last_status) + (() if r is None else (
                r.gear, r.target_gear, r.min_gear_index, r.max_gear_index, r.engine_rad_s, r.engine_rpm, r.clutch_mode,
                r.clutch_engagement, r.clutch_position, r.clutch_target, r.throttle, r.shift_timer_s, r.shifting,
                r.live_targets, r.overall_ratio)))
        st = DT.status()
        rows.append(tuple(getattr(st, f) for f in ("available", "hooks", "live_vehicles", "lost_restores", "applied_gear",
                                                     "applied_clutch", "applied_throttle", "applied_engine",
                                                     "applied_shift", "upshift_blocked", "prestep_calls",
                                                     "throttle_calls", "clutch_calls", "upshift_calls")))
        return rows

    def test_same_trace_as_the_c_car(self):
        py = self.trace(runtime.use_mock(quiet=True))
        c = self.trace(runtime.use_cabi(MOCK_DLL))
        self.assertEqual(len(py), len(c))
        for a, b in zip(py, c):
            self.assertEqual(a, b)
        self.assertGreater(py[-1][4], 0)   # the scenario did apply targets
        self.assertGreater(py[-1][7], 0)   # engine targets too


class TestSimRules(unittest.TestCase):
    def test_lapse_and_gears(self):
        self.assertEqual([sim.lapse(x) for x in (0, 10, 300, 5000)], [250, 50, 300, 2000])
        self.assertEqual(sim.gear_to_index(7, 0, 1, -1), 0)
        self.assertEqual(sim.gear_to_index(7, 0, 1, 6), 6)
        self.assertEqual(sim.gear_to_index(7, 0, 1, 7), -1)
        self.assertEqual(sim.index_to_gear(7, 0, 1, 0), -1)
        self.assertEqual(vehicle.Targets().clutch, 1.0)
        self.assertEqual(Targets(set=GEAR).set, GEAR)


if __name__ == "__main__":
    unittest.main()
