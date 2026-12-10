"""The game's UI apps (API 0.10, sdk/docs/ui_apps.md): the pure-Python mock registry and its rules, gta6mod.ui's
app_* names, gta6mod.phone's events (Watcher and on_change), the --phone scenario event, the phone_log example, and
the ctypes mirrors against gta6mod_mock.dll (same rules, same example lines)."""
import ctypes
import os
import runpy
import sys
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import joaat, phone, runtime, scenario, script, ui, ui_apps  # noqa: E402
from gta6mod.runtime.embedded import EmbeddedBackend  # noqa: E402
from gta6mod.ui_apps import (APP_CELLPHONE, APP_SHOP_MENU, PHONE_STATE_CAMERA, AppInfo, G6UiAppInfo,  # noqa: E402
                             G6UiAppsApi, UiAppsError, Why)

EXAMPLES = os.path.join(SDK, "examples", "python")
MOCK_DLLS = [os.path.join(SDK, "build", "gta6mod_mock.dll"), os.path.join(SDK, "build", "luau", "gta6mod_mock.dll")]
MOCK_DLL = max((p for p in MOCK_DLLS if os.path.exists(p)), key=os.path.getmtime, default=None)
CONTACTS = joaat("contacts_main")


def mock_has_apps(path) -> bool:
    if not path:
        return False
    try:
        return hasattr(ctypes.CDLL(path), "g6_mock_ui_app_set")
    except OSError:
        return False


def fresh():
    rt = runtime.use_mock(quiet=True)
    return rt, script.reset()


def info(app, active, state, why=Why.OK, registered=True) -> AppInfo:
    return AppInfo(app, True, registered, active, active, state, 0, 0, 0, 2 if active else 0, why)


class TestConstants(unittest.TestCase):
    def test_hashes(self):
        # the three ids the game's code compares (findings/phone/20 §1)
        self.assertEqual(joaat("cellphone"), APP_CELLPHONE)
        self.assertEqual(joaat("shop_menu"), APP_SHOP_MENU)
        self.assertEqual(joaat("phone_app_camera"), PHONE_STATE_CAMERA)
        self.assertEqual(ui.APP_CELLPHONE, APP_CELLPHONE)
        self.assertEqual(ui_apps.state_name(PHONE_STATE_CAMERA), "phone_app_camera")
        self.assertEqual(ui_apps.state_name(0xEDD9ECCD), "home_screen")  # seen live after launch(cellphone, 0)
        self.assertEqual(ui_apps.state_name(APP_CELLPHONE), "cellphone")
        self.assertEqual(ui_apps.state_name(joaat("to_app_contacts")), "to_app_contacts")
        self.assertIsNone(ui_apps.state_name(0x12345678))
        self.assertEqual(ui_apps.hash_of("Cellphone"), APP_CELLPHONE)
        self.assertEqual(ui_apps.hash_of(-1), 0xFFFFFFFF)

    def test_struct_layout_matches_the_header(self):
        # gta6mod.h, x64: checked against the C compiler in sdk/tests/c/headers_check.cpp
        self.assertEqual(ctypes.sizeof(G6UiAppInfo), 32)
        self.assertEqual(G6UiAppInfo.state.offset, 12)
        self.assertEqual(G6UiAppInfo.blocker.offset, 24)
        self.assertEqual(G6UiAppInfo.why.offset, 28)
        self.assertEqual(ctypes.sizeof(G6UiAppsApi), 8 + 8 * 8)


class TestMockRegistry(unittest.TestCase):
    def test_reads(self):
        rt, _ = fresh()
        self.assertTrue(ui.apps_available())
        self.assertEqual(ui.app_caps(), ui_apps.CAP_READ | ui_apps.CAP_LAUNCH | ui_apps.CAP_CLOSE)
        self.assertEqual(ui.app_list(), sorted([APP_CELLPHONE, APP_SHOP_MENU]))
        i = ui.app_info("cellphone")
        self.assertEqual((i.bound, i.registered, i.active, i.running, i.state, i.stack_depth, i.why),
                         (True, True, False, False, APP_CELLPHONE, 0, Why.OK))
        rt.backend.ui_apps.set_app(APP_CELLPHONE, True, state=CONTACTS)
        self.assertTrue(ui.app_is_active(APP_CELLPHONE) and ui.app_is_running(APP_CELLPHONE))
        self.assertEqual((ui.app_state(APP_CELLPHONE), ui.app_info(APP_CELLPHONE).stack_depth), (CONTACTS, 1))
        rt.backend.ui_apps.set_app(APP_CELLPHONE, True, running=False)
        i = ui.app_info(APP_CELLPHONE)
        self.assertEqual((i.active, i.running, i.blocker, i.state), (True, False, 1, APP_CELLPHONE))
        rt.backend.ui_apps.set_app(APP_CELLPHONE, False, running=True)   # running only while active
        self.assertFalse(ui.app_is_running(APP_CELLPHONE))
        i = ui.app_info(0x12345678)
        self.assertEqual((i.registered, i.state, i.why), (False, 0, Why.NOT_REGISTERED))
        rt.backend.ui_apps.set_app("my_app", True)
        self.assertIn(joaat("my_app"), ui.app_list())
        self.assertTrue(rt.backend.ui_apps.remove_app("my_app"))
        self.assertNotIn(joaat("my_app"), ui.app_list())

    def test_launch_and_close(self):
        rt, sched = fresh()
        b = rt.backend
        self.assertEqual(ui.app_launch(APP_CELLPHONE, "to_app_contacts"), 0)
        i = ui.app_info(APP_CELLPHONE)
        self.assertEqual((i.active, i.running, i.state), (True, True, joaat("to_app_contacts")))
        self.assertIn(("INFO", "mock-ui-apps", f"ui_apps: launch 0x{APP_CELLPHONE:08X} entry 0x{joaat('to_app_contacts'):08X}"),
                      b.logs)
        ui.app_close(APP_CELLPHONE)
        i = ui.app_info(APP_CELLPHONE)
        self.assertEqual((i.active, i.state), (False, APP_CELLPHONE))
        self.assertEqual(ui.app_launch("cellphone"), 0)
        self.assertEqual(ui.app_state(APP_CELLPHONE), APP_CELLPHONE)      # the default entry: an empty stack
        with self.assertRaises(UiAppsError) as e:
            ui.app_close(APP_CELLPHONE, 1)                                  # the flag's meaning is unknown: gated
        self.assertEqual(e.exception.status, ui_apps.E_NOT_IMPLEMENTED)
        self.assertTrue(ui.app_is_active(APP_CELLPHONE), "a refused close changed nothing")
        with self.assertRaises(UiAppsError) as e:
            ui.app_launch(0x12345678)
        self.assertEqual(e.exception.status, ui_apps.E_NOT_FOUND)
        b.ui_apps.set_calls(False)                                          # as [ui_apps] calls=0 in game
        self.assertEqual(ui.app_caps(), ui_apps.CAP_READ)
        with self.assertRaises(UiAppsError) as e:
            ui.app_launch(APP_CELLPHONE)
        self.assertEqual(e.exception.status, ui_apps.E_NOT_IMPLEMENTED)
        b.ui_apps.reset()
        self.assertEqual(ui.app_caps() & ui_apps.CAP_LAUNCH, ui_apps.CAP_LAUNCH)

    def test_calls_refused_in_a_ui_frame(self):
        rt, sched = fresh()
        seen = {}

        @ui.on_frame("t")
        def frame(_f):
            try:
                ui.app_launch(APP_CELLPHONE)
                seen["status"] = 0
            except UiAppsError as e:
                seen["status"] = e.status
            seen["read"] = ui.app_is_active(APP_CELLPHONE)                 # reads are fine in a frame
        self.addCleanup(ui._remove_all)
        rt.backend.ui.frame()
        self.assertEqual(seen, {"status": ui_apps.E_NOT_ON_SCRIPT_THREAD, "read": False})

    def test_no_layer(self):
        rt, _ = fresh()
        rt.backend.ui_apps = None
        self.assertFalse(ui.apps_available())
        self.assertEqual(ui.app_caps(), 0)
        with self.assertRaises(UiAppsError):
            ui.app_is_active(APP_CELLPHONE)


class TestWatcher(unittest.TestCase):
    def test_transitions(self):
        w = phone.Watcher()
        self.assertEqual(w.feed(info(APP_CELLPHONE, False, APP_CELLPHONE), 0), [])
        ev = w.feed(info(APP_CELLPHONE, True, APP_CELLPHONE), 16)
        self.assertEqual([(e.kind, e.screen, e.previous, e.at_ms) for e in ev], [("opened", APP_CELLPHONE, 0, 16)])
        self.assertEqual(w.feed(info(APP_CELLPHONE, True, APP_CELLPHONE), 32), [])
        ev = w.feed(info(APP_CELLPHONE, True, PHONE_STATE_CAMERA), 48)
        self.assertEqual([(e.kind, e.screen, e.previous) for e in ev], [("screen", PHONE_STATE_CAMERA, APP_CELLPHONE)])
        self.assertEqual(ev[0].screen_name, "phone_app_camera")
        # an unreadable frame keeps the last state: no flapping
        self.assertEqual(w.feed(info(APP_CELLPHONE, False, 0, why=Why.BAD_APP), 64), [])
        self.assertEqual(w.feed(info(APP_CELLPHONE, True, PHONE_STATE_CAMERA), 80), [])
        ev = w.feed(info(APP_CELLPHONE, False, APP_CELLPHONE), 96)
        self.assertEqual([(e.kind, e.screen) for e in ev], [("closed", PHONE_STATE_CAMERA)])
        # the app leaving the registry reads as closed
        w.feed(info(APP_CELLPHONE, True, CONTACTS), 112)
        ev = w.feed(info(APP_CELLPHONE, False, 0, why=Why.NOT_REGISTERED, registered=False), 128)
        self.assertEqual([e.kind for e in ev], ["closed"])

    def test_first_poll_open(self):
        w = phone.Watcher("cellphone")
        self.assertEqual([e.kind for e in w.feed(info(APP_CELLPHONE, True, CONTACTS))], ["opened"])

    def test_unbound_is_silent(self):
        w = phone.Watcher()
        for _ in range(3):
            self.assertEqual(w.feed(info(APP_CELLPHONE, False, 0, why=Why.UNBOUND)), [])


class TestPhoneEvents(unittest.TestCase):
    def test_on_change_and_scenario(self):
        rt, sched = fresh()
        seen = []
        phone.on_change(lambda ev: seen.append((ev.kind, ev.screen, ev.previous, ev.at_ms)))
        phone.on_change(lambda ev: seen.append(("second", ev.kind)))
        evs = [scenario.parse("phone", s) for s in ("open@96", "contacts_main@208", "0x4AA67983@304", "close@400")]
        scenario.drive(sched, rt.backend, 512, evs)
        self.assertEqual([s for s in seen if s[0] != "second"], [
            ("opened", APP_CELLPHONE, 0, 96),
            ("screen", CONTACTS, APP_CELLPHONE, 208),
            ("screen", PHONE_STATE_CAMERA, CONTACTS, 304),
            ("closed", PHONE_STATE_CAMERA, PHONE_STATE_CAMERA, 400),
        ])
        self.assertEqual([s[1] for s in seen if s[0] == "second"], ["opened", "screen", "screen", "closed"])
        self.assertEqual([s.name for s in sched.scripts], ["gta6mod.phone"])
        self.assertFalse(phone.is_open())
        self.assertEqual(phone.screen(), 0)
        sched.stop()
        self.assertNotIn(id(sched), phone._watchers)

    def test_helpers(self):
        rt, sched = fresh()
        rt.backend.phone_event(PHONE_STATE_CAMERA)
        self.assertTrue(phone.is_open())
        self.assertEqual((phone.screen(), phone.screen_name()), (PHONE_STATE_CAMERA, "phone_app_camera"))

    def test_parse(self):
        self.assertEqual(scenario.parse("phone", "open@16").value, "open")
        self.assertEqual(scenario.parse("phone", "close@16").value, "close")
        self.assertEqual(scenario.parse("phone", "contacts_main@16").value, CONTACTS)
        self.assertEqual(scenario.parse("phone", "0x4aa67983@16").value, PHONE_STATE_CAMERA)
        for spec in ("open", "@16", ""):
            with self.assertRaises(ValueError):
                scenario.parse("phone", spec)


EXAMPLE_LINES = [
    "[INFO] phonelog: ui apps: read yes, launch yes, close yes; phone registered (why ok)",
    "[INFO] phonelog: phone opened on cellphone",
    "[INFO] phonelog: phone screen cellphone -> contacts_main",
    "[INFO] phonelog: phone screen contacts_main -> phone_app_camera",
    "[INFO] phonelog: phone closed (last screen phone_app_camera)",
]
EXAMPLE_EVENTS = ["open@496", "contacts_main@1008", "phone_app_camera@1504", "close@2000"]


class TestExample(unittest.TestCase):
    def test_phone_log(self):
        rt, sched = fresh()
        runpy.run_path(os.path.join(EXAMPLES, "phone_log.py"), run_name="__gta6mod__")
        scenario.drive(sched, rt.backend, 2500, [scenario.parse("phone", s) for s in EXAMPLE_EVENTS])
        self.assertEqual([s.name for s in sched.scripts if s.error], [])
        logs = [f"[{lvl}] {src}: {msg}" for lvl, src, msg in rt.backend.logs if src == "phonelog"]
        self.assertEqual(logs, EXAMPLE_LINES)


def c_table(py: "ui_apps.PyUiApps"):
    """A g6_ui_apps_api built from ctypes callbacks into a PyUiApps: CUiApps over a real table without a DLL."""
    t = G6UiAppsApi()
    t.size, t.abi_major, t.abi_minor = ctypes.sizeof(G6UiAppsApi), 1, 0
    f = dict(G6UiAppsApi._fields_)

    def read(app, out):
        i = py.read(app)
        o = out.contents
        o.app, o.bound, o.registered, o.active, o.running = i.app, i.bound, i.registered, i.active, i.running
        o.state, o.stack_depth, o.flags, o.blocker, o.phase, o.why = i.state, i.stack_depth, i.flags, i.blocker, i.phase, int(i.why)
        return 0

    def lst(out, cap):
        ids = py.list()
        for k in range(min(cap, len(ids))):
            out[k] = ids[k]
        return len(ids)

    def launch(app, entry, res):
        st, r = py.launch(app, entry)
        res[0] = r
        return st

    keep = [f["caps"](py.caps), f["is_active"](lambda a: int(py.read(a).active)),
            f["is_running"](lambda a: int(py.read(a).running)), f["state"](lambda a: py.read(a).state),
            f["read"](read), f["list"](lst), f["launch"](launch), f["close"](lambda a, fl: py.close(a, fl))]
    t.caps, t.is_active, t.is_running, t.state, t.read, t.list, t.launch, t.close = keep
    return t, keep


class TestEmbedded(unittest.TestCase):
    class FakeG6:
        def __init__(self, addr):
            self.addr = addr

        def build_info(self):
            return 0, "1.0.2.1", "mock", "0" * 64, 0, 0

        def ui_proc(self, _name):
            return 0

        def log(self, *_a):
            pass

        def ui_apps_api(self):
            return self.addr

    def test_no_table(self):
        self.assertIsNone(EmbeddedBackend(self.FakeG6(0)).ui_apps)   # an address of 0: an older runtime

    def test_binds_the_address(self):
        py = ui_apps.PyUiApps()
        t, keep = c_table(py)
        b = EmbeddedBackend(self.FakeG6(ctypes.addressof(t)))
        self.assertIsNotNone(b.ui_apps)
        u = b.ui_apps
        py.set_app(APP_CELLPHONE, True, state=CONTACTS)
        i = u.read(APP_CELLPHONE)
        self.assertEqual((i.active, i.running, i.state, i.stack_depth, i.why), (True, True, CONTACTS, 1, Why.OK))
        self.assertEqual(u.list(), sorted([APP_CELLPHONE, APP_SHOP_MENU]))
        self.assertEqual(u.caps(), 7)
        self.assertEqual(u.launch(APP_SHOP_MENU, 5), (0, 0))
        self.assertTrue(py.read(APP_SHOP_MENU).active)
        self.assertEqual(u.close(APP_SHOP_MENU, 1), ui_apps.E_NOT_IMPLEMENTED)
        self.assertEqual(u.close(APP_SHOP_MENU, 0), 0)
        t.abi_major = 2
        self.assertIsNone(EmbeddedBackend(self.FakeG6(ctypes.addressof(t))).ui_apps, "another ABI major is refused")
        del keep


@unittest.skipUnless(mock_has_apps(MOCK_DLL), "gta6mod_mock.dll with ui apps not built (sdk/luau/build.cmd or cmake)")
class TestCMock(unittest.TestCase):
    def setUp(self):
        self.rt = runtime.use_cabi(MOCK_DLL)
        self.sched = script.reset()
        self.b = self.rt.backend
        self.b.ui_apps.reset()
        self.addCleanup(self.b.ui_apps.reset)

    def test_table_and_rules(self):
        from gta6mod.runtime.cabi import G6HostApi
        self.assertEqual(self.b.api.size, ctypes.sizeof(G6HostApi))
        self.assertEqual(self.b.ui_apps.t.size, ctypes.sizeof(G6UiAppsApi))
        self.assertEqual(ui.app_list(), sorted([APP_CELLPHONE, APP_SHOP_MENU]))
        i = ui.app_info(APP_CELLPHONE)
        self.assertEqual((i.registered, i.active, i.state, i.why), (True, False, APP_CELLPHONE, Why.OK))
        self.b.ui_apps.set_app(APP_CELLPHONE, True, running=False, state=CONTACTS)
        i = ui.app_info(APP_CELLPHONE)
        self.assertEqual((i.active, i.running, i.blocker, i.state, i.stack_depth, i.phase), (True, False, 1, CONTACTS, 1, 2))
        self.assertEqual(ui.app_info(0x12345678).why, Why.NOT_REGISTERED)
        # from the Python scheduler (outside g6_mock_step): the mock checks only for a UI frame
        self.assertEqual(ui.app_launch(APP_SHOP_MENU), 0)
        self.assertTrue(ui.app_is_active(APP_SHOP_MENU))
        with self.assertRaises(UiAppsError) as e:
            ui.app_close(APP_SHOP_MENU, 1)
        self.assertEqual(e.exception.status, ui_apps.E_NOT_IMPLEMENTED)

    def test_calls_in_a_tick(self):
        out = {}

        def tick():
            out["launch"] = self.b.ui_apps.launch(APP_CELLPHONE, joaat("to_app_taxi"))
            out["state"] = ui.app_state(APP_CELLPHONE)
            out["flag1"] = self.b.ui_apps.close(APP_CELLPHONE, 1)
            out["close"] = self.b.ui_apps.close(APP_CELLPHONE, 0)
            out["missing"] = self.b.ui_apps.launch(0x12345678, 0)
        sid = self.b.register_tick("ui_apps_test", tick)   # a C-side plugin tick: inside g6_mock_step
        self.addCleanup(lambda: self.b.api.script_unregister(sid))
        self.b.step(16)
        self.assertEqual(out, {"launch": (0, 0), "state": joaat("to_app_taxi"), "flag1": ui_apps.E_NOT_IMPLEMENTED,
                               "close": 0, "missing": (ui_apps.E_NOT_FOUND, 0)})
        self.assertFalse(ui.app_is_active(APP_CELLPHONE))

    def test_example_lines_match_the_python_mock(self):
        runpy.run_path(os.path.join(EXAMPLES, "phone_log.py"), run_name="__gta6mod__")
        scenario.drive(self.sched, self.b, 2500, [scenario.parse("phone", s) for s in EXAMPLE_EVENTS])
        self.assertEqual([s.name for s in self.sched.scripts if s.error], [])
        logs = [f"[{lvl}] {src}: {msg}" for lvl, src, msg in self.b.logs if src == "phonelog"] \
            if hasattr(self.b, "logs") else None
        if logs is not None:
            self.assertEqual(logs, EXAMPLE_LINES)


if __name__ == "__main__":
    unittest.main()
