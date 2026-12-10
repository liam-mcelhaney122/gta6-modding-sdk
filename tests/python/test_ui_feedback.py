"""On-screen feedback helpers (G-087: ui.busy_spinner) and mod values under ScriptDatastoreRoot (G-121:
gta6mod.datastore) on the Python mock. Offline only: nothing here says the game draws the spinner or that a UI row
shows a datastore value (unverified live; findings/phase5/43_ui_feedback_and_providers.md).

    python -m unittest discover -s sdk/tests/python -p test_ui_feedback.py -v
"""
import os
import sys
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import datastore, runtime, script, ui  # noqa: E402
from gta6mod.joaat import joaat, joaat_raw  # noqa: E402
from gta6mod.runtime.backend import NativeError  # noqa: E402

ADD_FROM_PATH, ADD_CONTAINER = 0xD7DB94AB78E8EBE4, 0x98BB14345BB68257
ADD_INT, ADD_FLOAT, ADD_BOOL = 0x267F9527F4350ADE, 0xEEE019373C7A9589, 0xBC95D3AE2ECA70D6
WRITE_FLOAT, REMOVE = 0xDF504BECEB15DA93, 0x0AE9938D0541F2DA
READ_INT, READ_BOOL = 0x570784D782597512, 0x5EEFBD4B6D7CD6EB


class _MockCase(unittest.TestCase):
    def setUp(self):
        self.rt = runtime.use_mock(quiet=True)
        self.b = self.rt.backend
        self.w = self.b.world
        script.reset()

    def tearDown(self):
        script.shutdown()

    def calls(self, h):
        return [s for c, s in self.b.calls if c == h]


class TestBusySpinner(_MockCase):
    def test_on_text_off(self):
        self.assertFalse(ui.busy_spinner_is_on())
        ui.busy_spinner("Saving...")
        self.assertTrue(ui.busy_spinner_is_on())
        self.assertEqual(self.w.busy_spinner_text, "Saving...")
        ui.busy_spinner("Saving again")     # a second SET replaces the text, the spinner stays on
        self.assertEqual(self.w.busy_spinner_text, "Saving again")
        ui.busy_spinner_off()
        self.assertFalse(ui.busy_spinner_is_on())
        self.assertIn(("INFO", "mock", "busyspinner: Saving..."), self.b.logs)
        self.assertIn(("INFO", "mock", "busyspinner off"), self.b.logs)

    def test_text_cut_like_the_game(self):
        ui.busy_spinner("x" * 300)
        self.assertEqual(len(self.w.busy_spinner_text), ui.BUSY_SPINNER_MAX_BYTES)
        ui.busy_spinner("a" * 126 + "é")  # a 2-byte character cut at byte 127 is dropped, as 0x1454f9210 does
        self.assertEqual(self.w.busy_spinner_text, "a" * 126)

    def test_rejects_non_text_and_frames(self):
        with self.assertRaises(TypeError):
            ui.busy_spinner(5)  # type: ignore[arg-type]
        seen = []

        @ui.on_frame("spin")
        def frame(_f):
            try:
                ui.busy_spinner("no")
            except NativeError as e:
                seen.append(e)
        self.b.ui.frame()
        ui.remove("spin")
        self.assertEqual(len(seen), 1)
        self.assertFalse(self.w.busy_spinner_on)


class TestDatastoreKeys(unittest.TestCase):
    def test_case_sensitive(self):
        # findings 37: the root immediate and the corpus's first key are case-sensitive joaat
        self.assertEqual(datastore.key("ScriptDatastoreRoot"), datastore.ROOT_KEY)
        self.assertEqual(datastore.key("playerInfo"), 0x87697C48)
        self.assertEqual(datastore.key("wantedInfo"), 0xF790A7D4)
        self.assertNotEqual(datastore.key("wantedInfo"), joaat("wantedInfo"))
        self.assertEqual(datastore.key(0x1234), 0x1234)
        self.assertEqual(datastore.key(-1), 0xFFFFFFFF)
        for bad in ("", "a.b"):
            with self.assertRaises(ValueError):
                datastore.key(bad)
        with self.assertRaises(TypeError):
            datastore.key(True)  # type: ignore[arg-type]


class TestDatastore(_MockCase):
    def test_container_and_values(self):
        hud = datastore.container("myModHud")
        self.assertEqual(hud.path, "ScriptDatastoreRoot.myModHud")
        # path 0 (NULL) and the case-sensitive key reach the native
        (path, k), = [(s[0], s[1]) for s in self.calls(ADD_FROM_PATH)]
        self.assertEqual((path, k & 0xFFFFFFFF), (0, joaat_raw(b"myModHud")))
        speed = hud.add_float("speed", 1.5)
        lap = hud.add_int("lap", 3)
        shown = hud.add_bool("visible", True)
        sub = hud.container("best")
        best = sub.add_int("ms", -1)
        self.assertEqual(best.path, "ScriptDatastoreRoot.myModHud.best.ms")
        speed.set(42.5)
        lap.set(4)
        shown.set(False)
        best.set(0xFFFFFFFF)               # u32 range is accepted and passed as the same 32 bits
        ds = self.w.datastore
        self.assertEqual(ds[speed.id][3], 42.5)
        self.assertEqual(ds[lap.id][3], 4)
        self.assertEqual(ds[shown.id][3], False)
        self.assertEqual(ds[best.id][3], -1)
        self.assertEqual(ds[sub.id][0], hud.id)
        self.assertEqual((speed.value, lap.value, shown.value), (42.5, 4, False))
        self.assertIn(("INFO", "mock", f"datastore: id {speed.id} = 42.5"), self.b.logs)
        # the read natives see the writes
        from gta6mod import natives as N  # noqa: N812
        self.assertEqual(N.DATABINDING.DATABINDING_READ_INT(lap.id), 4)
        self.assertEqual(N.DATABINDING._DATABINDING_READ_DATA_BOOL(shown.id), 0)

    def test_adds_are_cached(self):
        hud = datastore.container("myModHud")
        self.assertIs(datastore.container("myModHud"), hud)
        a = hud.add_int("lap")
        self.assertIs(hud.add_int("lap", 9), a)       # no second add native
        self.assertEqual(len(self.calls(ADD_INT)), 1)
        self.assertEqual(len(self.calls(ADD_FROM_PATH)), 1)
        with self.assertRaises(datastore.DatastoreError):
            hud.add_float("lap")                       # the key is an int already
        with self.assertRaises(datastore.DatastoreError):
            hud.container("lap")

    def test_value_checks(self):
        e = datastore.container("c").add_int("i")
        for bad in (1.5, "1", True):
            with self.assertRaises(TypeError):
                e.set(bad)
        for bad in (1 << 32, -(1 << 31) - 1):
            with self.assertRaises(ValueError):
                e.set(bad)

    def test_closed_store_raises_and_adds_nothing(self):
        self.w.datastore_open = False
        with self.assertRaises(datastore.DatastoreError):
            datastore.container("myModHud")
        self.assertEqual(self.w.datastore, {})
        self.w.datastore_open = True
        hud = datastore.container("myModHud")         # nothing was cached by the failed call
        self.assertTrue(hud.id)

    def test_remove_and_stop(self):
        hud = datastore.container("myModHud")
        e = hud.add_float("speed")
        sub = hud.container("best")
        sub.add_int("ms")
        other = datastore.container("other")
        other.add_bool("b")
        hud.remove()
        self.assertEqual(len(self.calls(REMOVE)), 1)
        self.assertTrue(sub.removed)
        with self.assertRaises(datastore.DatastoreError):
            e.set(1.0)
        with self.assertRaises(datastore.DatastoreError):
            sub.add_int("x")
        hud.remove()                                   # a second remove does nothing
        self.assertEqual(len(self.calls(REMOVE)), 1)
        self.assertEqual({v[1] for v in self.w.datastore.values()}, {datastore.key("other"), datastore.key("b")})
        again = datastore.container("myModHud")       # a removed top-level container is added anew
        self.assertIsNot(again, hud)
        script.shutdown()                              # the stop event removes what is left
        self.assertEqual(self.w.datastore, {})
        self.assertEqual(len(self.calls(REMOVE)), 3)

    def test_from_a_script(self):
        out = []

        @script.register("hud")
        def main():
            c = datastore.container("raceHud")
            t = c.add_float("time")
            for i in range(3):
                t.set(i * 0.5)
                yield script.wait(100)
            out.append(t.value)
        script.run_for(500)
        self.assertEqual(out, [1.0])
        self.assertEqual(len(self.calls(WRITE_FLOAT)), 3)


if __name__ == "__main__":
    unittest.main()
