"""gta6mod.ui.draw (HUD drawing, UI ABI 1.1): checks, the mock transcript, the hud_gauge example against its Luau twin
(immediate and retained), the wire format, and the C mock through ctypes.

    python -I -m unittest discover -s sdk/tests/python -v

What a real overlay draws (pixels, draw lists, limits) is checked by ui_test.exe (sdk/runtime/loader/tests/ui), not
here: the mocks only record calls.
"""
import ctypes
import math
import os
import runpy
import sys
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import runtime, script, ui  # noqa: E402
from gta6mod.runtime import cabi  # noqa: E402
from gta6mod.runtime import embedded_ui as E  # noqa: E402
from gta6mod.ui import draw  # noqa: E402

import _ui_log  # noqa: E402
from test_embedded_ui import FakeRetained, drive, embedded, immediate  # noqa: E402
from test_ui import MOCK_DLL  # noqa: E402

EXAMPLES = os.path.join(SDK, "examples", "python")
GAUGE_EVENTS = [("ui_menu", "0@0")]
NAN, INF = float("nan"), float("inf")


def every_primitive(frame):
    """One call of each primitive (shared by the parity tests)."""
    draw.rect_filled(10, 20, 110, 70, draw.rgba(255, 255, 0), rounding=4)
    with draw.clip(0, 0, 50.25, 60.75):
        draw.line(1, 2, 300, 400, (1, 0, 0), thickness=2.5)
    draw.polyline([(1, 1), (5, 9), (9, 1)], (0, 1, 0, 0.5), thickness=1.5, closed=True)
    draw.polyline([(1, 1), (5, 9)], draw.WHITE)
    draw.convex_poly_filled([(100, 18), (102.6, 100), (97.4, 100)], draw.rgba(255, 59, 48))
    draw.circle(500, 400, 20, draw.WHITE, thickness=2, segments=32)
    draw.circle_filled(500, 400, 5.5, draw.BLACK)
    draw.arc(500, 400, 30, -math.pi, 0.0, (0, 0, 1), thickness=3)
    draw.ring_filled(500, 400, 20, 28, 0.0, math.pi / 2, draw.rgba(255, 0, 255, 128), segments=16)
    draw.rect(410, 440, 470, 470, draw.WHITE, rounding=4, thickness=1)
    draw.set_layer("foreground")
    draw.text(560, 330, "N", size=24, align="center", valign="middle")
    draw.text(400, 250, "rpm\nx1000", color=(1, 1, 1, 0.65), align="right", valign="bottom")
    draw.set_layer("background")


EVERY_PRIMITIVE = """frame prims
  draw rect_filled 10.0,20.0 110.0,70.0 #ffff00ff round=4.0
  draw clip 0.0,0.0 50.2,60.8
  draw line 1.0,2.0 300.0,400.0 #ff0000ff w=2.5
  draw unclip
  draw polyline 3 points from 1.0,1.0 closed #00ff0080 w=1.5
  draw polyline 2 points from 1.0,1.0 open #ffffffff w=1.0
  draw convex_poly_filled 3 points from 100.0,18.0 #ff3b30ff
  draw circle 500.0,400.0 r=20.0 #ffffffff seg=32 w=2.0
  draw circle_filled 500.0,400.0 r=5.5 #000000ff seg=0
  draw arc 500.0,400.0 r=30.0 -3.142..0.000 #0000ffff seg=0 w=3.0
  draw ring_filled 500.0,400.0 r=20.0..28.0 0.000..1.571 #ff00ff80 seg=16
  draw rect 410.0,440.0 470.0,470.0 #ffffffff round=4.0 w=1.0
  draw layer foreground
  draw text 560.0,330.0 size=24.0 #ffffffff center middle N
  draw text 400.0,250.0 size=0.0 #ffffffa6 right bottom rpm\\nx1000
  draw layer background
"""


def fresh():
    rt = runtime.use_mock(quiet=True)
    return rt, script.reset()


class TestChecks(unittest.TestCase):
    """The rules of runtime/src/ui_draw_check.h, raised before any backend sees the call."""

    def setUp(self):
        self.rt, self.sched = fresh()
        self.addCleanup(ui._remove_all)
        self.errors = []

        def bad(frame):
            for fn in self.calls:
                with self.assertRaises((ValueError, TypeError), msg=fn):
                    fn()
                self.errors.append(fn)
        ui.hud("bad", bad)

    calls = [
        lambda: draw.line(NAN, 0, 1, 1, draw.WHITE),
        lambda: draw.line(0, 0, INF, 1, draw.WHITE),
        lambda: draw.line(0, 0, 2e6, 1, draw.WHITE),
        lambda: draw.line(0, 0, 1e39, 1, draw.WHITE),          # beyond float: infinite in C
        lambda: draw.line(0, 0, 1, 1, draw.WHITE, thickness=0),
        lambda: draw.line(0, 0, 1, 1, draw.WHITE, thickness=300),
        lambda: draw.line(0, 0, 1, 1, (1, NAN, 0)),
        lambda: draw.line(0, 0, 1, 1, 2 ** 32),
        lambda: draw.line(0, 0, 1, 1, (1, 0)),
        lambda: draw.polyline([(1, 1)], draw.WHITE),
        lambda: draw.polyline([(1, 1)] * 4097, draw.WHITE),
        lambda: draw.convex_poly_filled([(1, 1), (2, 2)], draw.WHITE),
        lambda: draw.circle(0, 0, -1, draw.WHITE),
        lambda: draw.circle(0, 0, 1, draw.WHITE, segments=2),
        lambda: draw.circle_filled(0, 0, 1, draw.WHITE, segments=513),
        lambda: draw.circle_filled(0, 0, 1, draw.WHITE, segments=3.5),
        lambda: draw.arc(0, 0, 1, 0, 1e5, draw.WHITE),
        lambda: draw.ring_filled(0, 0, 5, 5, 0, 1, draw.WHITE),
        lambda: draw.rect(0, 0, 1, 1, draw.WHITE, rounding=-1),
        lambda: draw.rect_filled(0, 0, NAN, 1, draw.WHITE),
        lambda: draw.text(0, 0, "x", size=0.5),
        lambda: draw.text(0, 0, "x", size=600),
        lambda: draw.text(0, 0, "x" * 4097),
        lambda: draw.text(0, 0, "x", align="middle"),
        lambda: draw.set_layer("top"),
        lambda: draw.push_clip_rect(0, 0, NAN, 1),
        lambda: draw.rgba(256, 0, 0),
    ]

    def test_bad_input_raises_before_the_backend(self):
        self.rt.backend.ui.frame()
        self.assertEqual(len(self.errors), len(self.calls))
        self.assertEqual(self.rt.backend.ui.transcript, "frame bad\n")   # nothing reached the mock

    def test_limits_are_inclusive(self):
        ui._remove_all()
        ok = []
        ui.hud("edge", lambda f: ok.extend([
            draw.line(-1e6, 1e6, 0, 0, draw.WHITE, thickness=256),
            draw.text(0, 0, "x" * 4096, size=512),
            draw.circle(0, 0, 1e6, draw.WHITE, segments=512),
            draw.text(0, 0, "a\0never", size=1),           # a C string ends at the NUL
        ]))
        self.rt.backend.ui.frame()
        self.assertEqual(ok, [True] * 4)
        self.assertIn("draw text 0.0,0.0 size=1.0 #ffffffff left top a\n", self.rt.backend.ui.transcript)

    def test_outside_a_frame_does_nothing_and_logs_once(self):
        draw._outside_logged[0] = False
        self.assertFalse(draw.line(0, 0, 1, 1, draw.WHITE))
        self.assertFalse(draw.text(0, 0, "x"))
        warns = [m for lvl, src, m in self.rt.backend.logs if src == "ui.draw"]
        self.assertEqual(len(warns), 1, warns)
        self.assertIn("outside a ui.on_frame", warns[0])
        with self.assertRaises(ValueError):    # bad input still raises outside a frame
            draw.line(NAN, 0, 1, 1, draw.WHITE)

    def test_colors(self):
        self.assertEqual(draw.rgba(1, 2, 3, 4), 0x04030201)
        self.assertEqual(draw.to_rgba((1, 0, 0)), 0xFF0000FF)
        self.assertEqual(draw.to_rgba((2, -1, 0.5, 0.6)), 0x99_80_00_FF)   # clamped, round half up
        self.assertEqual(draw.to_rgba(0x11223344), 0x11223344)
        with self.assertRaises(TypeError):
            draw.to_rgba(True)


class TestMockTranscript(unittest.TestCase):
    def setUp(self):
        self.rt, self.sched = fresh()
        self.addCleanup(ui._remove_all)

    def test_every_primitive(self):
        self.assertTrue(draw.available())
        ui.hud("prims", every_primitive)
        self.rt.backend.ui.set_menu_open(False)
        self.assertEqual(self.rt.backend.ui.frame(), 1)   # a HUD runs while the menu is hidden
        self.assertEqual(self.rt.backend.ui.transcript, EVERY_PRIMITIVE)
        self.assertEqual(self.rt.backend.ui.errors, 0)

    def test_clip_left_pushed_is_an_error(self):
        ui.hud("leaky", lambda f: draw.push_clip_rect(0, 0, 1, 1))
        self.rt.backend.ui.frame()
        self.assertIn("error: ui frame 'leaky' left 1 clip rect(s) pushed", self.rt.backend.ui.transcript)
        self.assertEqual(self.rt.backend.ui.errors, 1)

    def test_pop_without_push_is_refused(self):
        ui.hud("pop", lambda f: draw.pop_clip_rect())
        self.rt.backend.ui.frame()
        self.assertIn("draw pop_clip_rect rejected: no clip rect of this callback is pushed", self.rt.backend.ui.transcript)

    def test_text_size_and_viewport_anywhere(self):
        self.assertEqual(draw.text_size("8888"), (28.0, 13.0))
        self.assertEqual(draw.text_size("8888\n88", size=26), (56.0, 52.0))
        self.assertEqual(draw.text_size(""), (0.0, 13.0))
        self.assertEqual(draw.text_size("a\n"), (7.0, 13.0))
        v = draw.viewport()
        self.assertEqual((v.width, v.height, v.dpi_scale, v.font_size), (1920.0, 1080.0, 1.0, 13.0))

    def test_hud_is_on_frame_always(self):
        runs = []
        ui.hud("h", lambda f: runs.append(f.menu_open))
        self.rt.backend.ui.set_menu_open(False)
        self.rt.backend.ui.frame()
        self.assertEqual(runs, [False])
        with self.assertRaises(ValueError):
            ui.hud("h", lambda f: None)


class TestGaugeParity(unittest.TestCase):
    """sdk/examples/python/hud_gauge.py equals its Luau twin's transcript (sdk/tests/ui/hud_gauge.ui.txt)."""

    def tearDown(self):
        ui._remove_all()

    def test_immediate_equals_luau(self):
        rt, sched, log = immediate(os.path.join(EXAMPLES, "hud_gauge.py"), 1000, GAUGE_EVENTS)
        self.assertEqual(log.text(), _ui_log.read("hud_gauge.ui.txt"))
        self.assertEqual(rt.backend.ui.errors, 0)

    def test_retained_equals_luau(self):
        rt, sched, target, eui = embedded()
        self.assertTrue(eui.draw_available)
        runpy.run_path(os.path.join(EXAMPLES, "hud_gauge.py"), run_name="__gta6mod__")
        log = _ui_log.UiLog()
        drive(rt, sched, target, 1000, GAUGE_EVENTS, log)
        self.assertEqual(log.text(), _ui_log.read("hud_gauge.ui.txt"))
        self.assertEqual((target.errors, eui.t.refused), (0, 0))

    def test_the_needle_moves_with_the_mock_value(self):
        frames = _ui_log.frames(_ui_log.read("hud_gauge.ui.txt"))
        needles = {ms: [ln for ln in t.splitlines() if "convex_poly_filled" in ln][0] for ms, t in frames.items()}
        self.assertGreaterEqual(len(set(needles.values())), 4)
        self.assertIn("frame hud_gauge", frames[0])
        shift = [ms for ms, t in frames.items() if "r=7.5 #ff3b30ff" in t]       # shift light on: 7800 rpm >= redline
        self.assertEqual(shift, list(range(768, 1008, 16)))   # the fourth mock step (768 ms on)


class TestRetainedWire(unittest.TestCase):
    def setUp(self):
        self.addCleanup(ui._remove_all)

    def test_every_primitive_round_trips(self):
        rt, sched, target, eui = embedded()
        ui.hud("prims", every_primitive)
        sched.tick()
        target.frame()
        self.assertEqual(target.transcript, EVERY_PRIMITIVE)
        self.assertEqual(eui.t.refused, 0)

    def test_left_clip_is_closed_in_the_program_and_logged(self):
        rt, sched, target, eui = embedded()
        ui.hud("leaky", lambda f: (draw.push_clip_rect(0, 0, 1, 1), draw.pop_clip_rect(), draw.pop_clip_rect(),
                                  draw.push_clip_rect(1, 1, 2, 2)))
        sched.tick()
        target.frame()
        self.assertEqual(target.transcript, "frame leaky\n  draw clip 0.0,0.0 1.0,1.0\n  draw unclip\n"
                                            "  draw clip 1.0,1.0 2.0,2.0\n  draw unclip\n")
        errs = [m for lvl, src, m in rt.backend.logs if lvl == "ERROR" and src == "leaky"]
        self.assertTrue(any("pop_clip_rect without push_clip_rect" in m for m in errs), errs)
        self.assertTrue(any("left 1 clip rect(s) pushed" in m for m in errs), errs)

    def test_a_version_1_runtime_keeps_widgets_and_gets_no_drawing(self):
        rt, sched, target, eui = embedded(version=1)
        self.assertFalse(eui.draw_available)
        drawn = []

        @ui.hud("old")
        def old(frame):
            ui.text("widgets still work")
            drawn.append(draw.line(0, 0, 1, 1, draw.WHITE))
        sched.tick()
        target.frame()
        self.assertEqual(target.transcript, "frame old\n  text widgets still work\n")
        self.assertEqual(drawn, [False])
        self.assertFalse(draw.available())
        self.assertEqual(draw.text_size("x"), (0.0, 0.0))

    def test_program_versions(self):
        rec = E.Recorder(E.Results(), 1)
        self.assertEqual(rec.finish()[4:6], b"\x01\x00")
        rec = E.Recorder(E.Results())
        rec.draw("line", (0.0, 0.0, 1.0, 1.0, draw.WHITE, 1.0))
        prog = rec.finish()
        self.assertEqual(prog[4:6], b"\x02\x00")


@unittest.skipUnless(MOCK_DLL, "build the C mock first (sdk\\luau\\build.cmd builds sdk/build/luau/gta6mod_mock.dll)")
class TestCMock(unittest.TestCase):
    """The same calls through gta6mod_mock.dll's g6_ui_draw_api (ctypes): the C mock writes the same lines."""

    def setUp(self):
        self.rt = runtime.use_cabi(MOCK_DLL)
        self.sched = script.reset()
        self.b = self.rt.backend
        self.addCleanup(ui._remove_all)

    def test_struct_layout_matches_the_header(self):
        self.assertEqual(ctypes.sizeof(cabi.G6UiDrawApi), 8 + 15 * 8)
        self.assertEqual(ctypes.sizeof(cabi.G6UiViewport), 32)
        self.assertEqual(ctypes.sizeof(cabi.G6UiVec2), 8)
        self.assertTrue(self.b.ui.draw_available)
        self.assertEqual((self.b.ui.dapi.abi_major, self.b.ui.dapi.abi_minor), (1, 1))
        self.assertEqual(self.b.ui.dapi.size, ctypes.sizeof(cabi.G6UiDrawApi))

    def test_same_transcript_as_the_python_mock(self):
        ui.hud("prims", every_primitive)
        self.b.ui.set_menu_open(False)
        self.assertEqual(self.b.ui.frame(), 1)
        self.b.ui.set_menu_open(True)
        self.assertEqual(self.b.ui.transcript, EVERY_PRIMITIVE)
        self.assertEqual(self.b.ui.errors, 0)

    def test_gauge_example_same_transcript(self):
        # The needle is set directly (no game clock: the C mock's g6_mock_step would also tick C scripts that other
        # tests of this process may have left registered).
        def frames(ui_backend):
            g = runpy.run_path(os.path.join(EXAMPLES, "hud_gauge.py"), run_name="__gta6mod__")
            out = []
            for rpm, gear in ((0, "N"), (800, "N"), (4321.5, "2"), (7500, "3"), (9999, "R")):
                g["view"].update(rpm=float(rpm), gear=gear)
                self.assertEqual(ui_backend.frame(), 1)
                out.append(ui_backend.transcript)
            ui._remove_all()
            return out
        c_frames = frames(self.b.ui)
        rt, sched = fresh()
        p_frames = frames(rt.backend.ui)
        self.assertEqual(c_frames, p_frames)
        self.assertEqual(len(set(c_frames)), 5)

    def test_text_size_and_viewport_equal_the_python_mock(self):
        c = self.b.ui
        for text, size in (("8888", 0.0), ("8888\n88", 26.0), ("", 0.0), ("a\n", 0.0), ("Jäson", 12.5)):
            self.assertEqual(c.text_size(size, text), runtime.use_mock(quiet=True).backend.ui.text_size(size, text),
                             (text, size))
        v = c.viewport()
        self.assertEqual((v.width, v.height, v.dpi_scale, v.font_size), (1920.0, 1080.0, 1.0, 13.0))

    def test_the_c_mock_refuses_what_ui_draw_check_refuses(self):
        d = self.b.ui.dapi
        seen = []

        def raw(frame):
            seen.append(d.line(NAN, 0, 1, 1, 0xFFFFFFFF, 1))
            seen.append(d.circle_filled(0, 0, 1, 0xFFFFFFFF, 2))
            seen.append(d.text(0, 0, 0, 0xFFFFFFFF, 3, b"x"))
            seen.append(d.set_layer(2))
            seen.append(d.line(0, 0, 1, 1, 0xFFFFFFFF, 1))
        ui.hud("raw", raw)
        self.b.ui.frame()
        self.assertEqual(seen, [0, 0, 0, 0, 1])
        t = self.b.ui.transcript
        self.assertIn("draw line rejected: coordinate not finite or out of range", t)
        self.assertIn("draw circle_filled rejected: segments not 0 or 3..512", t)
        self.assertIn("draw text rejected: unknown align bits", t)
        self.assertIn("draw set_layer rejected: unknown layer", t)
        self.assertEqual(self.b.ui.errors, 4)
        self.assertEqual(d.line(0, 0, 1, 1, 0xFFFFFFFF, 1), 0)   # outside a frame: nothing

    def test_a_1_0_table_gives_widgets_and_no_drawing(self):
        # A copy of the mock's UI table cut to the UI ABI 1.0 size: what a 1.0 runtime hands out.
        old = cabi.G6UiApi()
        ctypes.memmove(ctypes.byref(old), ctypes.byref(self.b.ui.api), cabi.UI_API_SIZE_1_0)
        old.size = cabi.UI_API_SIZE_1_0
        self.assertIsNone(cabi.ui_draw_table(old))
        u = cabi.CAbiUi(self.b, old)
        self.assertFalse(u.draw_available)
        self.assertFalse(u.draw("line", (0.0, 0.0, 1.0, 1.0, 0xFFFFFFFF, 1.0)))
        self.assertIsNotNone(cabi.ui_draw_table(self.b.ui.api))


if __name__ == "__main__":
    unittest.main()
