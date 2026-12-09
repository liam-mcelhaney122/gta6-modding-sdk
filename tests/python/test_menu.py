"""gta6mod.menu: every check of sdk/tests/c/menu_mock_test.cpp (the C++ gta6mod/menu.hpp) on the pure-Python mock and
on gta6mod_mock.dll, the native_menu example's draw log against sdk/tests/draw/native_menu.draw.txt (the log the C++
twin and the Luau run must equal too), Mod.menu's release on stop, and claims while open."""
import ctypes
import os
import runpy
import sys
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))
sys.path.insert(0, os.path.dirname(__file__))

import _ui_log  # noqa: E402
from gta6mod import runtime, scenario, script  # noqa: E402
from gta6mod.menu import Menu, MenuStyle, _slug  # noqa: E402

EXAMPLE = os.path.join(SDK, "examples", "python", "trainer_native_menu.py")
DRAW_LOG = os.path.join(SDK, "tests", "draw", "native_menu.draw.txt")
MOCK_DLLS = [os.path.join(SDK, "build", "gta6mod_mock.dll"), os.path.join(SDK, "build", "luau", "gta6mod_mock.dll")]
MOCK_DLL = max((p for p in MOCK_DLLS if os.path.exists(p)), key=os.path.getmtime, default=None)
# The scenario of sdk/tests/draw/native_menu.draw.txt (its header).
PRESSES = ["KEY_F4@96", "KEY_ENTER@160", "KEY_DOWN@224", "KEY_ENTER@256", "KEY_DOWN@320", "KEY_LEFT@352",
           "KEY_LEFT@384", "KEY_DOWN@448", "KEY_RIGHT@480", "KEY_DOWN@544", "KEY_ENTER@576", "KEY_DOWN@640",
           "KEY_LEFT@672", "KEY_UP@736", "KEY_ENTER@768", "KEY_BACKSPACE@832", "KEY_DOWN@896+600", "KEY_BACKSPACE@1600"]
LOGS = ["god mode ON", "healed", "time scale 0.75", "time scale 0.50", "clock 22:00 (Night)", "max wanted level 4",
        "wanted level cleared"]


def has_draw(path) -> bool:
    if not path:
        return False
    try:
        return hasattr(ctypes.CDLL(path), "g6_mock_draw_transcript")
    except OSError:
        return False


HAS_C = has_draw(MOCK_DLL)


def fresh_c():
    rt = runtime.use_cabi(MOCK_DLL)
    rt.backend.input_reset()
    rt.backend.draw.reset()
    return rt


def text_only(t: str) -> str:
    """Text lines without their position and size (only the C mock measures text)."""
    return "".join((ln.split('" ')[0] + '"' if ln.startswith("text ") else ln) + "\n" for ln in t.splitlines())


class Harness:
    """menu_mock_test.cpp's driver: tick() runs the test menu, then the transcript of that tick is kept and the
    backend steps (16 ms). Keys are host keys held from now until the next tick (tap) or for HOLD ms."""

    def __init__(self, rt):
        self.b = rt.backend
        self.menu = Menu("Test Trainer")
        self.god = self.healed = self.spawned = False
        self.speed, self.weather, self.items = 1.0, 0, 3
        self.was_open = False
        self.tr = ""

    def tick(self):
        m = self.menu
        self.was_open = m.begin()
        if not self.was_open:
            return
        self.god = m.toggle("God mode", self.god, "You take no damage")
        if m.button("Heal"):
            self.healed = True
        self.speed = m.slider("Speed", self.speed, 0.5, 3.0, 0.25)
        self.weather = m.choice("Weather", self.weather, ["Sunny", "Rain", "Fog"])
        if m.submenu("Vehicles", "Spawn and fix vehicles"):
            if m.button("Spawn a car"):
                self.spawned = True
            for i in range(self.items):
                m.info(f"Slot {i}", "empty")
            m.end_submenu()
        m.end()

    def step(self, frames=1):
        for _ in range(frames):
            self.tick()
            self.tr = self.b.draw.transcript
            self.b.step(16)

    def tap(self, key):
        self.b.press_input(key, 0)
        self.step(2)

    def hold(self, key, ms):
        self.b.press_input(key, ms)

    def has(self, s):
        return s in self.tr


class MenuChecks:
    """The checks of menu_mock_test.cpp, in its order."""

    def make(self):
        raise NotImplementedError

    def test_menu_mock_checks(self):
        h = Harness(self.make())
        b, m = h.b, h.menu
        self.assertTrue(b.draw is not None and b.input is not None, "host has draw and input tables")

        h.step(3)
        self.assertTrue(not m.is_open() and h.tr == "", "closed: nothing drawn")

        b.press_input("KEY_F4", 0)          # the opening tick draws nothing, the next one draws the menu
        h.step()
        self.assertTrue(m.is_open() and not h.was_open, "F4 opens the menu (shown from the next tick)")
        h.step()
        self.assertIn("rect 80.0 80.0 480.0 84.0 #2F6FB0FF", h.tr, "header bar")
        self.assertIn('text "Test Trainer"', h.tr, "title text")
        self.assertTrue(h.has('text "MAIN"') and h.has('text "1 / 5"'), "subtitle: page and position")
        self.assertIn("rect 80.0 202.0 480.0 42.0 #F0F0F0EB", h.tr, "first row highlighted")
        for s in ('text "God mode"', 'text "Off"', 'text "< 1.00 >"', 'text "< Sunny >"'):
            self.assertIn(s, h.tr, "rows with values")
        self.assertIn('text "You take no damage"', h.tr, "description of the selected row")

        h.tap("KEY_ENTER")
        self.assertTrue(h.god, "Enter on 'God mode' turns it on")
        self.assertIn('text "On"', h.tr, "row shows On")

        h.tap("KEY_DOWN")
        self.assertTrue(h.has("rect 80.0 244.0 480.0 42.0 #F0F0F0EB") and h.has('text "2 / 5"'), "Down moves the highlight")
        h.tap("KEY_ENTER")
        self.assertTrue(h.healed, "Enter on 'Heal' fires the button")

        h.tap("KEY_DOWN")
        h.tap("KEY_RIGHT")
        h.tap("KEY_RIGHT")
        self.assertTrue(h.speed == 1.5 and h.has('text "< 1.50 >"'), f"Right steps the slider ({h.speed})")

        h.tap("KEY_DOWN")
        for _ in range(3):
            h.tap("KEY_RIGHT")
        self.assertEqual(h.weather, 0, "choice cycles and wraps")

        for _ in range(4):
            h.tap("KEY_UP")
        self.assertIn('text "5 / 5"', h.tr, "Up from the first row wraps to the last")

        h.tap("KEY_ENTER")
        self.assertTrue(h.has('text "VEHICLES"') and h.has('text "Spawn a car"') and not h.has('text "God mode"'),
                        "submenu page shown")
        h.tap("KEY_ENTER")
        self.assertTrue(h.spawned, "button in the submenu")

        h.items = 20                        # a long page scrolls: 1 + 20 rows, 10 visible
        for _ in range(15):
            h.tap("KEY_DOWN")
        self.assertTrue(h.has('text "16 / 21"') and h.has('text "Slot 14"') and not h.has('text "Spawn a car"'),
                        "list scrolls with the selection")
        self.assertIn("▲", h.tr, "scroll hint shown")

        h.hold("KEY_DOWN", 640)             # holding Down repeats after the delay
        h.step(41)
        self.assertTrue(not h.has('text "16 / 21"') and not h.has('text "17 / 21"'), "held Down moved more than one row")

        h.tap("KEY_BACKSPACE")
        self.assertTrue(h.has('text "MAIN"') and h.has('text "5 / 5"'),
                        "Backspace returns to the main page with its selection")

        h.tap("KEY_BACKSPACE")
        self.assertTrue(not m.is_open() and h.tr == "", "Backspace on the main page closes the menu")

        b.press_input("KEY_F4", 0)          # budget: the menu stays far below the per-frame item budget
        h.step(2)
        h.tick()
        self.assertGreater(b.draw.screen().items_left, 140, "menu uses few draw entries")
        b.step(16)
        m.release()


class TestMenuPython(MenuChecks, unittest.TestCase):
    def make(self):
        script.reset()
        return runtime.use_mock(quiet=True)


@unittest.skipUnless(HAS_C, "build an API 0.6 gta6mod_mock.dll first (sdk/luau/build.cmd)")
class TestMenuC(MenuChecks, unittest.TestCase):
    def make(self):
        script.reset()
        return fresh_c()


class TestMenuUnits(unittest.TestCase):
    def setUp(self):
        script.reset()
        self.rt = runtime.use_mock(quiet=True)
        self.b = self.rt.backend

    def test_slug_and_action_names(self):
        self.assertEqual(_slug("Native Trainer"), "native_trainer")
        self.assertEqual(_slug("  My -- Trainer! 2 "), "my_trainer_2")
        self.assertEqual(_slug("Ünï"), "n")            # non-ASCII bytes are separators, as in C++
        self.assertEqual(_slug("!!!"), "menu")
        self.assertEqual(len(_slug("x" * 60)), 40)
        m = Menu("Native Trainer")
        for part in ("open", "up", "down", "left", "right", "select", "back"):
            self.assertNotEqual(self.b.input.find(f"menu.native_trainer.{part}"), 0)
        self.assertEqual(self.b.input.bindings(self.b.input.find("menu.native_trainer.open")), "KEY_F4, PAD_RB+PAD_LEFT")
        m2 = Menu("Native Trainer")                      # a second menu of that title shares the actions
        self.assertEqual(m2._act, m._act)
        m.release()
        self.assertEqual(self.b.input.find("menu.native_trainer.open"), 0)

    def test_values_are_returned(self):
        m = Menu("Values")
        m.set_open(True)
        self.assertTrue(m.begin())
        self.assertIs(m.toggle("t", True), True)         # not selected / no key: unchanged
        self.assertEqual(m.slider("i", 3, 0, 5), 3)
        self.assertEqual(m.slider("f", 1.0, 0.5, 3.0, 0.25), 1.0)
        self.assertEqual(m.choice("c", 7, ["a", "b"]), 1)  # clamped into range, as C++
        self.assertEqual(m.choice("e", 2, []), 2)
        m.end()
        rows = [(r.label, r.value) for r in m._rows]
        self.assertEqual(rows, [("t", "On"), ("i", "< 3 >"), ("f", "< 1.00 >"), ("c", "< b >")])
        m.release()

    def test_empty_page_and_closed_menu(self):
        m = Menu("Empty", MenuStyle(x=100, width=300))
        self.assertFalse(m.begin())
        m.end()                                            # closed: draws nothing
        self.assertEqual(self.b.draw.transcript, "")
        m.set_open(True)
        self.assertTrue(m.begin())
        m.end()
        tr = self.b.draw.transcript
        self.assertIn("rect 100.0 80.0 300.0 84.0 #2F6FB0FF", tr)
        self.assertIn('text "(empty)"', tr)
        self.assertNotIn(" / ", tr)
        m.release()

    def test_no_input_layer(self):
        self.b.input = None
        m = Menu("No input")
        self.assertFalse(m.begin())
        m.set_open(True)
        self.assertTrue(m.begin())                         # no keys, but it can still be opened from code
        m.button("x")
        m.end()
        self.assertIn('text "No input"', self.b.draw.transcript)
        m.release()

    def test_no_draw_layer(self):
        pydraw, self.b.draw = self.b.draw, None
        m = Menu("No draw")
        m.set_open(True)
        self.assertTrue(m.begin())
        self.assertFalse(m.button("x"))
        m.end()                                            # nothing to draw on: nothing happens
        self.assertEqual(pydraw.transcript, "")
        m.release()

    def test_claims_while_open(self):
        b = self.b
        b.input_event("larp_page", True)
        m = Menu("Claims")
        b.step(16)
        self.assertEqual(b.input.page.claim_keys, set())
        b.press_input("KEY_F4", 0)
        m.begin()
        b.step(16)
        self.assertTrue({0x26, 0x28, 0x25, 0x27, 0x0D, 0x08} <= b.input.page.claim_keys)   # arrows, Enter, Backspace
        self.assertNotIn(0x73, b.input.page.claim_keys)                                     # F4 (open) is never claimed
        m.set_open(False)
        b.step(16)
        self.assertEqual(b.input.page.claim_keys, set())
        m.release()


class TestExample(unittest.TestCase):
    def run_example(self, rt, ms=1700):
        sched = script.reset()
        runpy.run_path(EXAMPLE, run_name="__gta6mod__")
        log = _ui_log.UiLog()
        b = rt.backend

        def record(t):
            tr = b.draw.transcript
            if tr:
                log.add(t, tr)
            else:
                log.gap()
        scenario.drive(sched, b, ms, [scenario.parse("press", p) for p in PRESSES], after_tick=record)
        self.assertEqual([s.name for s in sched.scripts if s.error], [])
        return sched, log

    def test_pure_mock(self):
        rt = runtime.use_mock(quiet=True)
        sched, log = self.run_example(rt)
        self.assertEqual([msg for _, src, msg in rt.backend.logs if src == "native_trainer"], LOGS)
        want = _ui_log.read(DRAW_LOG)
        self.assertEqual(text_only(log.text()), text_only(want))   # every line; text without its GDI size
        w = rt.backend.world
        self.assertTrue(rt.backend.player.invincible)
        self.assertEqual((w.max_wanted_level, round(w.time_scale, 2)), (4, 0.5))
        b = rt.backend
        sched.stop()                                               # the stop event: the menu's actions go
        self.assertEqual(b.input.find("menu.native_trainer.open"), 0)

    @unittest.skipUnless(HAS_C, "build an API 0.6 gta6mod_mock.dll first (sdk/luau/build.cmd)")
    def test_c_mock_equals_the_shared_log(self):
        # gta6mod_mock.dll has no mock world from Python: the natives the example calls get stubs (the menu's
        # drawing does not depend on them), found by a pure-mock run.
        py = runtime.use_mock(quiet=True)
        self.run_example(py)
        hashes = {h for h, _ in py.backend.calls}
        rt = fresh_c()
        for h in hashes:
            rt.backend.mock_register_native(h, lambda call: call.ret.__setitem__(0, 0x100))
        sched, log = self.run_example(rt)
        self.assertEqual(log.text(), _ui_log.read(DRAW_LOG))       # line for line, as the C++ menu and the Luau run
        sched.stop()


if __name__ == "__main__":
    unittest.main()
