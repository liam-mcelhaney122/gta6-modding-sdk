"""gta6mod.draw (the draw layer, API 0.7): colours and styles, the engine rules (alpha 0, off canvas, budget, images
and their handles, the text cache, layers, ui-frame refusal) on the pure-Python mock and on gta6mod_mock.dll, and
parity of the two engines (every line except text sizes, which only the C mock measures)."""
import ctypes
import os
import sys
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import draw, runtime  # noqa: E402
from gta6mod import draw_engine as E  # noqa: E402

MOCK_DLLS = [os.path.join(SDK, "build", "gta6mod_mock.dll"), os.path.join(SDK, "build", "luau", "gta6mod_mock.dll")]
MOCK_DLL = max((p for p in MOCK_DLLS if os.path.exists(p)), key=os.path.getmtime, default=None)


def mock_has_draw(path) -> bool:
    if not path:
        return False
    try:
        return hasattr(ctypes.CDLL(path), "g6_mock_draw_transcript")
    except OSError:
        return False


HAS_C = mock_has_draw(MOCK_DLL)
RED_2x2 = bytes([255, 0, 0, 255] * 4)


def use_py():
    rt = runtime.use_mock(quiet=True)
    return rt.backend


def use_c():
    rt = runtime.use_cabi(MOCK_DLL)
    rt.backend.draw.reset()
    rt.backend.step(16)
    return rt.backend


def lines(b) -> list[str]:
    return b.draw.transcript.splitlines()


class TestColorAndStyle(unittest.TestCase):
    def test_color(self):
        self.assertEqual(draw.Color(255, 0, 0).rgba(), 0xFF0000FF)
        self.assertEqual(draw.Color.hex(0x2F6FB0), draw.Color(47, 111, 176, 255))
        self.assertEqual(draw.Color.hex(0xE5B53A, 128).a, 128)
        self.assertEqual(draw.white.with_alpha(0).rgba(), 0xFFFFFF00)
        self.assertEqual(draw.Color(), draw.white)
        self.assertEqual(tuple(draw.yellow), (240, 200, 80, 255))
        self.assertEqual((draw.red.r, draw.red.g, draw.red.b, draw.red.a), (224, 50, 50, 255))
        for c, want in [((1, 2, 3), 0x010203FF), ((1, 2, 3, 4), 0x01020304), (0x11223344, 0x11223344),
                        (draw.transparent, 0)]:
            self.assertEqual(draw.to_rgba(c), want)
        with self.assertRaises(ValueError):
            draw.Color(256, 0, 0)
        with self.assertRaises(TypeError):
            draw.to_rgba("red")
        with self.assertRaises(TypeError):
            draw.to_rgba(True)
        with self.assertRaises(ValueError):
            draw.to_rgba(-1)

    def test_style_to_c(self):
        self.assertEqual(draw.TextStyle().to_c(), (None, 32.0, 400, 0))
        self.assertEqual(draw.TextStyle(size=40, bold=True, shadow=True).to_c(), (None, 40.0, 700, E.TEXT_SHADOW))
        self.assertEqual(draw.TextStyle(italic=True, align="right", weight=300, font="Arial").to_c(),
                         ("Arial", 32.0, 300, E.TEXT_ITALIC | E.TEXT_RIGHT))
        self.assertEqual(draw.TextStyle(align="center").to_c()[3], E.TEXT_CENTER)
        with self.assertRaises(ValueError):
            draw.TextStyle(align="middle")


class Rules:
    """Engine rules, run on both backends (subclasses set make())."""

    def make(self):
        raise NotImplementedError

    def setUp(self):
        self.b = self.make()

    def test_rects(self):
        self.assertTrue(draw.available())
        self.assertTrue(draw.rect(100, 100, 400, 60, draw.Color(0, 0, 0, 160)))
        self.assertTrue(draw.rect(0, 0, 10, 10, draw.transparent))        # alpha 0: ok, nothing drawn
        self.assertTrue(draw.rect(1920, 0, 10, 10, draw.white))           # off the canvas: ok, nothing drawn
        self.assertTrue(draw.rect(-10, 0, 10, 10, draw.white))            # ends at x = 0: nothing
        self.assertFalse(draw.rect(0, 0, 0, 10, draw.white))              # no size
        self.assertEqual(draw.status(), draw.INVALID_ARG)
        self.assertFalse(draw.rect(0, float("nan"), 1, 1, draw.white))
        self.assertTrue(draw.outline(10, 20, 100, 50, 2, draw.red))
        self.assertEqual(lines(self.b), [
            "rect 100.0 100.0 400.0 60.0 #000000A0",
            "rect 10.0 20.0 100.0 2.0 #E03232FF", "rect 10.0 68.0 100.0 2.0 #E03232FF",
            "rect 10.0 22.0 2.0 46.0 #E03232FF", "rect 108.0 22.0 2.0 46.0 #E03232FF"])
        self.assertEqual(draw.screen().items_left, 195)

    def test_budget(self):
        ok = [draw.rect(i, 0, 1, 1, draw.white) for i in range(205)]
        self.assertEqual(ok.count(True), 200)
        self.assertEqual(draw.status(), draw.INTERNAL)
        self.assertEqual(draw.screen().items_left, 0)
        self.assertFalse(draw.text("late", 0, 0))
        self.b.step(16)
        self.assertEqual(draw.screen().items_left, 200)                  # a new frame
        self.assertEqual(lines(self.b), [])

    def test_layer(self):
        self.assertTrue(draw.layer(3))
        self.assertTrue(draw.layer(-1))                                    # the game's order: no line
        self.assertFalse(draw.layer(12))
        self.assertEqual(lines(self.b), ["layer 3"])

    def test_images(self):
        img = draw.image(2, 2, RED_2x2)
        self.assertTrue(img)
        self.assertEqual((img.width, img.height), (2, 2))
        self.assertTrue(img.draw(10, 20, 30, 40))
        self.assertTrue(img.draw_ex(10, 20, 30, 40, rotation=45, tint=draw.grey, u1=0.5))
        self.assertTrue(img.draw(10, 20, 30, 40, draw.transparent))       # tint alpha 0: nothing
        n = img.id & 0xFFFF
        self.assertEqual(lines(self.b), [f"image {n} 10.0 20.0 30.0 40.0 #FFFFFFFF",
                                         f"image {n} 10.0 20.0 30.0 40.0 #969696FF uv 0.000 0.000 0.500 1.000 rot 45.0"])
        live = self.b.draw.live_images
        old = img.id
        img.destroy()
        self.assertFalse(img)
        self.assertFalse(img.draw(0, 0, 1, 1))
        self.assertEqual(self.b.draw.image_destroy(old), draw.INVALID_ARG)  # destroyed already
        for _ in range(5):                                                  # released once unused for 4 frames
            self.b.step(16)
        self.assertEqual(self.b.draw.live_images, live - 1)
        self.assertEqual(self.b.draw.image(old, 0, 0, 1, 1, 0xFFFFFFFF), draw.INVALID_ARG)   # a stale handle
        again = draw.image(2, 2, RED_2x2)                                  # the slot comes back with a new generation
        self.assertEqual(again.id & 0xFFFF, old & 0xFFFF)
        self.assertNotEqual(again.id, old)
        self.assertEqual(self.b.draw.image(old, 0, 0, 1, 1, 0xFFFFFFFF), draw.INVALID_ARG)

    def test_image_arguments(self):
        self.assertFalse(draw.image(2, 2, RED_2x2[:-1]))                  # too few bytes: refused before the C side
        self.assertEqual(draw.status(), draw.INVALID_ARG)
        self.assertFalse(draw.image(0, 2, b""))
        self.assertFalse(draw.image(4097, 1, bytes(4097 * 4)))
        self.assertFalse(draw.image(2, 2, RED_2x2, stride=4))
        with self.assertRaises(TypeError):
            draw.image(2, 2, 16)                                          # not bytes (bytes(16) would be 16 zeros)
        self.assertTrue(draw.image(2, 2, bytearray(RED_2x2)))
        with draw.image(2, 2, bytes(range(256))[:12] + bytes(4), stride=8) as img:  # padded rows: 2 rows of 8 bytes
            self.assertTrue(img)
        self.assertFalse(img)

    def test_text_cache(self):
        live = self.b.draw.live_images
        for _ in range(3):
            self.assertTrue(draw.text("Hello", 120, 112))
            self.b.step(16)
        self.assertEqual(self.b.draw.live_images, live + 1)               # one image for the same text
        self.assertTrue(draw.text("Hello", 120, 112, draw.yellow))        # another colour is another image
        self.assertEqual(self.b.draw.live_images, live + 2)
        for _ in range(126):                                                # unused 120 frames + the release delay
            self.b.step(16)
        self.assertEqual(self.b.draw.live_images, live)
        self.assertFalse(draw.text("", 0, 0))
        self.assertFalse(draw.text("a\0b", 0, 0))
        self.assertFalse(draw.text("x" * 1025, 0, 0))
        self.assertFalse(draw.text("x", 0, 0, size=600))                   # beyond 512 px
        self.assertFalse(draw.text("x", 0, 0, weight=950))

    def test_text_alignment_uses_the_measured_width(self):
        w, h = draw.text_size("Right", size=27)
        self.assertGreater(w, 0)
        self.assertGreater(h, 0)
        self.assertTrue(draw.text("Right", 500, 112, size=27, align="right"))
        self.assertTrue(draw.text("Mid", 500, 200, size=27, align="center"))
        cw, _ = draw.text_size("Mid", size=27)
        got = lines(self.b)
        self.assertEqual(got[0], f'text "Right" {500 - w:.1f} 112.0 {w:.1f} {h:.1f}')
        self.assertTrue(got[1].startswith(f'text "Mid" {500 - cw / 2:.1f} 200.0 {cw:.1f}'))

    def test_screen(self):
        s = draw.screen()
        self.assertEqual((s.width, s.height, s.pixel_width, s.pixel_height, s.items_left), (1920.0, 1080.0, 1920, 1080, 200))
        self.b.draw.set_screen(3840, 2160)
        s2 = draw.screen()
        self.assertEqual((s2.pixel_width, s2.pixel_height), (3840, 2160))
        self.assertGreater(s2.frame, 0)
        self.b.draw.set_screen(10, 10)                                     # implausible: back to 1920 x 1080
        self.assertEqual(draw.screen().pixel_height, 1080)


class TestRulesPython(Rules, unittest.TestCase):
    def make(self):
        return use_py()

    def test_refused_in_a_ui_frame(self):
        self.b.ui.in_frame = True
        try:
            self.assertFalse(draw.rect(0, 0, 10, 10, draw.white))
            self.assertEqual(draw.status(), draw.NOT_ON_SCRIPT_THREAD)
        finally:
            self.b.ui.in_frame = False

    def test_no_draw_layer(self):
        self.b.draw = None
        self.assertFalse(draw.available())
        self.assertFalse(draw.rect(0, 0, 10, 10, draw.white))
        self.assertEqual(draw.status(), draw.NOT_IMPLEMENTED)
        self.assertFalse(draw.image(2, 2, RED_2x2))
        self.assertEqual(draw.text_size("x"), (0.0, 0.0))
        self.assertEqual(draw.screen(), draw.Screen())

    def test_last_frame(self):
        draw.rect(1, 2, 3, 4, draw.white)
        self.b.step(16)
        self.assertEqual(self.b.draw.last_frame, "rect 1.0 2.0 3.0 4.0 #FFFFFFFF\n")
        self.assertEqual(self.b.draw.transcript, "")


@unittest.skipUnless(HAS_C, "build an API 0.7 gta6mod_mock.dll first (sdk/luau/build.cmd)")
class TestRulesC(Rules, unittest.TestCase):
    def make(self):
        return use_c()

    def test_struct_sizes_match_the_header(self):
        from gta6mod.draw import G6DrawApi, G6DrawScreen, G6DrawSprite, G6DrawTextStyle
        from gta6mod.runtime.cabi import G6HostApi
        self.assertEqual([ctypes.sizeof(t) for t in (G6DrawTextStyle, G6DrawScreen, G6DrawSprite)], [32, 40, 44])
        self.assertEqual(self.b.draw.t.size, ctypes.sizeof(G6DrawApi))      # the C sizeof(g6_draw_api)
        self.assertEqual(self.b.api.size, ctypes.sizeof(G6HostApi))
        self.assertGreaterEqual(self.b.api.version_minor, 7)


@unittest.skipUnless(HAS_C, "build an API 0.7 gta6mod_mock.dll first (sdk/luau/build.cmd)")
class TestParity(unittest.TestCase):
    """One drawing script over several frames through PyDraw and through gta6mod_mock.dll: the same lines (text
    lines compared without their GDI-measured position and size), image numbers, live textures and budgets."""

    def script(self, b):
        out = []
        img = None
        for frame in range(140):
            if frame == 0:
                img = draw.image(2, 2, RED_2x2)
            draw.rect(frame, 10, 50, 20, (10, 20, 30, 200))
            if frame < 5 or frame % 40 == 0:
                draw.text(f"t{frame % 3}", 100, 100, draw.white, size=27, shadow=frame % 2 == 0)
            if frame < 30:
                img.draw_ex(5, 5, 64, 64, rotation=frame * 3.5, u0=0.25, v1=0.75)
            if frame == 30:
                img.destroy()
            if frame == 50:
                for i in range(210):
                    draw.rect(i * 0.37, 500, 0.5, 0.5, draw.white)
            if frame % 25 == 0:
                draw.layer(frame % 12)
            norm = [ln.split('" ')[0] + '"' if ln.startswith("text ") else ln for ln in lines(b)]
            out.append((norm, b.draw.live_images, draw.screen().items_left))
            b.step(16)
        return out

    def test_same_lines(self):
        py = self.script(use_py())
        c = self.script(use_c())
        self.assertEqual(len(py), len(c))
        self.assertTrue(any(ln.startswith("image ") and " rot " in ln for ln in py[1][0]))   # the script drew
        self.assertTrue(any(ln.startswith('text "t') for ln in py[0][0]))
        self.assertEqual(py[50][2], 0)                                                       # the budget ran out
        self.assertLess(py[135][1], py[3][1])                                                # textures were released
        for i, (a, b) in enumerate(zip(py, c)):
            self.assertEqual(a, b, f"frame {i}")


if __name__ == "__main__":
    unittest.main()
