"""The input layer (sdk/docs/input.md): binding text, edges and holds, chords, the input gate, the ini, claims (the
DISABLE_CONTROL_ACTION fallback and LarpCity's page v2), injection, the script layer (Mod.action / on_action / claim /
inject), the example mod, and parity of the Python engine with the C engine in gta6mod_mock.dll."""
import ctypes
import os
import runpy
import sys
import tempfile
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import input_engine as E  # noqa: E402
from gta6mod import runtime, scenario, script  # noqa: E402
from gta6mod.game import Key, Mod, Pad, PadBit, chord, player, threshold  # noqa: E402
from gta6mod.input import PadState  # noqa: E402

EXAMPLES = os.path.join(SDK, "examples", "python")
MOCK_DLLS = [os.path.join(SDK, "build", "gta6mod_mock.dll"), os.path.join(SDK, "build", "luau", "gta6mod_mock.dll")]
MOCK_DLL = max((p for p in MOCK_DLLS if os.path.exists(p)), key=os.path.getmtime, default=None)
FRAME = 16


def mock_has_input(path) -> bool:
    if not path:
        return False
    try:
        return hasattr(ctypes.CDLL(path), "g6_mock_input_page")
    except OSError:
        return False


def fresh():
    rt = runtime.use_mock(quiet=True)
    return rt, script.reset()


def raw(buttons=0, lt=0.0, keys=(), slot=0, connected=True) -> E.Raw:
    r = E.Raw()
    r.pads[slot] = E.Pad(connected, buttons, 0, lt)
    r.keys = set(keys)
    return r


class TestBindings(unittest.TestCase):
    def test_canonical_text(self):
        self.assertEqual(E.canonical(" pad_rb , key_2 "), "PAD_RB, KEY_2")
        self.assertEqual(E.canonical("PAD_LB+PAD_A, KEY_LSHIFT+KEY_F5"), "PAD_LB+PAD_A, KEY_LSHIFT+KEY_F5")
        self.assertEqual(E.canonical("PAD_LT>0.3"), "PAD_LT>0.30")
        self.assertEqual(E.canonical("PAD_LT>0.12"), "PAD_LT")           # the default threshold is not written
        self.assertEqual(E.canonical("PAD1_RS_UP, KEY_0x45, KEY_0x7C"), "PAD1_RS_UP, KEY_E, KEY_F13")
        self.assertEqual(E.canonical("none"), "")
        self.assertEqual(E.canonical(""), "")

    def test_errors(self):
        for bad, why in [("PAD_NOPE", "unknown input"), ("PAD_RB+", "ends with '+'"), ("PAD_A+PAD_A", "twice"),
                         ("PAD_A+PAD_B+PAD_X+PAD_Y+PAD_LB", "more than 4"), ("KEY_0x01", "unknown input"),
                         ("PAD_RB>0.5", "unknown input"), ("PAD_LT>1.5", "unknown input"), ("PAD4_A", "unknown input"),
                         (",".join(["PAD_A"] * 9), "more than 8")]:
            with self.subTest(bad=bad):
                with self.assertRaises(E.BindingError) as cm:
                    E.parse_bindings(bad)
                self.assertIn(why, str(cm.exception))

    def test_tokens(self):
        self.assertEqual(Pad.RB, "PAD_RB")
        self.assertEqual(Pad.slot(1).LT, "PAD1_LT")
        self.assertEqual(Key["2"], "KEY_2")
        self.assertEqual(Key.PGUP, "KEY_PGUP")
        self.assertEqual(Pad.LB + Pad.A, "PAD_LB+PAD_A")
        self.assertEqual(chord(Key.LCTRL, Key.E), "KEY_LCTRL+KEY_E")
        self.assertEqual(Pad.LT.at(0.3), "PAD_LT>0.30")
        self.assertEqual(threshold(Pad.RT, 0.5), "PAD_RT>0.50")

    def test_page_bits(self):
        # GameInput bits on the page (docs/larp_input_page_v2.md), not XInput's
        self.assertEqual(E.gi_from_xinput(PadBit.RB), 0x800)
        self.assertEqual(E.gi_from_xinput(PadBit.LB | PadBit.A), 0x404)
        self.assertEqual(E.gi_from_xinput(PadBit.START | PadBit.BACK | PadBit.UP), 0x43)
        for name, x in E.BUTTONS.items():
            self.assertEqual(E.xinput_from_gi(E.gi_from_xinput(x)), x, name)


class Frames:
    """Drive an Engine tick by tick."""

    def __init__(self, e: E.Engine):
        self.e, self.t = e, 0

    def tick(self, r=None, gate=0):
        self.e.update(r or raw(), gate, self.t)
        self.t += FRAME
        return self


class TestEngine(unittest.TestCase):
    def setUp(self):
        self.e = E.Engine()
        st, self.up, _ = self.e.register("t.up", E.DIGITAL, "PAD_RB, KEY_2")
        st2, self.down, _ = self.e.register("t.down", E.DIGITAL, "PAD_LB+PAD_RB")
        st3, self.clutch, _ = self.e.register("t.clutch", E.ANALOG, "PAD_LT>0.3, KEY_3")
        self.assertEqual((st, st2, st3), (0, 0, 0))
        self.f = Frames(self.e).tick()

    def s(self, aid):
        return self.e.state(aid)

    def test_edges_and_held_time(self):
        self.f.tick(raw(PadBit.RB))
        s = self.s(self.up)
        self.assertEqual((s.pressed, s.just_pressed, s.held_ms, s.value), (True, True, 0, 1.0))
        self.f.tick(raw(PadBit.RB)).tick(raw(PadBit.RB))
        self.assertEqual(self.s(self.up).held_ms, 32)
        self.f.tick()
        s = self.s(self.up)
        self.assertEqual((s.pressed, s.just_released, s.held_ms), (False, True, 48))
        self.f.tick()
        self.assertEqual((self.s(self.up).just_released, self.s(self.up).held_ms), (False, 0))
        self.f.tick(raw(keys=[ord("2")]))
        self.assertTrue(self.s(self.up).just_pressed)   # the key binding

    def test_most_specific_chord_wins_and_latches(self):
        self.f.tick(raw(PadBit.LB)).tick(raw(PadBit.LB | PadBit.RB))
        self.assertTrue(self.s(self.down).just_pressed)
        self.assertFalse(self.s(self.up).pressed)
        self.f.tick(raw(PadBit.RB))                         # the modifier lets go, RB still held
        self.assertTrue(self.s(self.down).just_released)
        self.assertFalse(self.s(self.up).pressed)           # latched until RB is released
        self.f.tick().tick(raw(PadBit.RB))
        self.assertTrue(self.s(self.up).just_pressed)

    def test_modifier_after_the_key_is_no_chord(self):
        self.f.tick(raw(PadBit.RB)).tick(raw(PadBit.LB | PadBit.RB))
        self.assertTrue(self.s(self.up).pressed)
        self.assertFalse(self.s(self.down).pressed)

    def test_held_at_registration_counts_from_the_next_press(self):
        self.f.tick(raw(PadBit.X))
        _, aid, _ = self.e.register("t.x", E.DIGITAL, "PAD_X")
        self.f.tick(raw(PadBit.X))
        self.assertFalse(self.s(aid).pressed)
        self.f.tick().tick(raw(PadBit.X))
        self.assertTrue(self.s(aid).just_pressed)

    def test_gate_releases_and_needs_a_new_press(self):
        self.f.tick(raw(lt=0.5))
        self.assertTrue(self.s(self.clutch).just_pressed)
        for gate in (E.GATE_UNFOCUSED, E.GATE_MENU, E.GATE_STOPPED):
            with self.subTest(gate=gate):
                self.f.tick(raw(lt=0.5), gate)
                s = self.s(self.clutch)
                self.assertEqual((s.pressed, s.just_released, s.value), (False, True, 0.0))
                self.assertEqual(self.e.pad_state(0).lt, 0.0)
                self.f.tick(raw(lt=0.5))            # still held when the gate opens: no press
                self.assertFalse(self.s(self.clutch).pressed)
                self.f.tick().tick(raw(lt=0.5))
                self.assertTrue(self.s(self.clutch).just_pressed)

    def test_analog_value_below_the_threshold(self):
        self.f.tick(raw(lt=0.2))
        s = self.s(self.clutch)
        self.assertFalse(s.pressed)
        self.assertAlmostEqual(s.value, 0.2, places=6)
        self.f.tick(raw(keys=[ord("3")]))
        self.assertEqual((self.s(self.clutch).pressed, self.s(self.clutch).value), (True, 1.0))

    def test_registration_rules(self):
        st, again, _ = self.e.register("t.up", E.DIGITAL, "PAD_Y")
        self.assertEqual((st, again), (0, self.up))
        self.assertEqual(self.e.bindings_text(self.up), "PAD_Y")
        st, _, err = self.e.register("t.up", E.ANALOG, "PAD_Y")
        self.assertEqual(st, E.E_INVALID_ARG)
        self.assertIn("another kind", err)
        self.assertEqual(self.e.register("T.Bad", E.DIGITAL, "")[0], E.E_INVALID_ARG)
        self.assertEqual(self.e.unregister(self.up), 0)
        self.assertIsNone(self.e.state(self.up))
        _, newid, _ = self.e.register("t.up", E.DIGITAL, "PAD_Y")
        self.assertNotEqual(newid, self.up)          # a stale id never names the new action

    def test_modal_shuts_other_owners(self):
        # input ABI 1.1: "menu" holds the modal; its own action reads, t.* read released, t.up's claim is suspended
        _, nav, _ = self.e.register("menu.nav", E.DIGITAL, "PAD_RB")
        self.assertEqual(self.e.modal_set("menu", True), E.OK)
        self.assertEqual(self.e.modal_set("menu", True), E.OK)                 # again: no change
        self.assertEqual((self.e.modal_held(), self.e.modal_held("menu"), self.e.modal_held("t")), (1, 1, 0))
        self.e.claim_set(self.up, True)
        self.f.tick()                                                           # an idle frame first (a new action)
        self.f.tick(raw(PadBit.RB, lt=0.5))
        self.assertTrue(self.s(nav).just_pressed)
        self.assertFalse(self.s(self.up).pressed)
        self.assertEqual((self.s(self.clutch).pressed, self.s(self.clutch).value), (False, 0.0))
        self.assertFalse(self.e.page_claims())                                  # t.up's claim suspended
        self.assertEqual(self.e.pad_state(0).buttons & PadBit.RB, PadBit.RB)    # raw reads are not gated
        self.assertEqual(self.e.modal_set("Bad Name", True), E.E_INVALID_ARG)
        self.assertEqual(self.e.modal_set("menu", False), E.OK)
        self.f.tick(raw(PadBit.RB))
        self.assertFalse(self.s(self.up).pressed)                               # held over the end: no press
        self.assertTrue(self.e.page_claims())                                   # the claim is back
        self.f.tick().tick(raw(PadBit.RB))
        self.assertTrue(self.s(self.up).just_pressed)

    def test_modal_owners(self):
        self.assertTrue(E._belongs("menu", "menu") and E._belongs("menu", "menu.a.b"))
        self.assertFalse(E._belongs("menu", "menus.a") or E._belongs("menu.a", "menu"))
        for i in range(E.MAX_MODALS):
            self.assertEqual(self.e.modal_set(f"m{i}", True), E.OK)
        self.assertEqual(self.e.modal_set("one_more", True), E.E_INTERNAL)
        self.assertEqual(self.e.modal_set("nobody", False), E.OK)
        e = E.Engine()
        plugin = object()
        e.modal_set("x", True, plugin)
        e.modal_set("y", True, None)
        e.unregister_owner(plugin)                                              # a plugin's modals end with it
        self.assertEqual((e.modal_held("x"), e.modal_held("y")), (0, 1))
        # injection of another owner is kept but not sent
        e.update(raw(), 0, 0)
        e.inject_set("y.inj", E.Pad(False, PadBit.A))
        e.inject_set("z", E.Pad(False, PadBit.B))
        active, pad = e.inject_combined()
        self.assertEqual((active, pad.buttons), (True, PadBit.A))

    def test_any_pad_merges_the_page(self):
        r = raw()
        r.page = E.Pad(True, PadBit.B, 0, 0.0, 0.7)
        self.f.tick(r)
        p = self.e.pad_state(None)
        self.assertEqual((p.buttons & PadBit.B, round(p.rt, 3)), (PadBit.B, 0.7))
        self.assertEqual(self.e.pad_state(0).buttons, 0)


class TestIni(unittest.TestCase):
    def test_round_trip_and_overrides(self):
        e = E.Engine()
        e.register("mt.shift_up", E.DIGITAL, "PAD_RB, KEY_2", "Shift up")
        _, clutch, _ = e.register("mt.clutch", E.ANALOG, "PAD_A, KEY_3")
        self.assertTrue(e.unsaved)
        e.rebind(clutch, "pad_lt, KEY_3")
        text = e.ini_write()
        self.assertIn("; Shift up (default: PAD_RB, KEY_2)\nmt.shift_up = PAD_RB, KEY_2\n", text)
        self.assertIn("mt.clutch = PAD_LT, KEY_3\n", text)
        text += "PAD_RB = INPUT_VEH_HORN, 0x1234ABCD\n"
        e2 = E.Engine()
        self.assertEqual(e2.ini_parse(text), (0, ""))
        _, c2, _ = e2.register("mt.clutch", E.ANALOG, "PAD_A, KEY_3")
        self.assertEqual(e2.bindings_text(c2), "PAD_LT, KEY_3")     # the file wins over the defaults
        self.assertEqual(e2.claim_map[0].actions, [E.joaat("INPUT_VEH_HORN"), 0x1234ABCD])
        self.assertEqual(e2.ini_write(), E.Engine.ini_write(e2))
        e3 = E.Engine()
        e3.ini_parse(e2.ini_write())
        e3.register("mt.clutch", E.ANALOG, "PAD_A, KEY_3")
        self.assertEqual(e3.ini_write(), e2.ini_write())             # stable: mt.shift_up kept unregistered

    def test_bad_lines_are_skipped(self):
        e = E.Engine()
        bad, first = e.ini_parse("[bindings]\nmt.a = PAD_NOPE\nno equals\nmt.b = PAD_A\n[claim_actions]\nPAD_Q = INPUT_X\n"
                                 "PAD_A = jump\n[other]\nwhatever = 1\n")
        self.assertEqual(bad, 4)
        self.assertIn("line 2 (mt.a): unknown input", first)
        self.assertEqual(e.overrides, {"mt.b": "PAD_A"})

    def test_mock_backend_reads_and_saves_the_file(self):
        rt, sched = fresh()
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "gta6mod_input.ini")
            with open(path, "w", encoding="utf-8") as f:
                f.write("[bindings]\nmt.shift_up = PAD_Y\n")
            rt.backend.input_config(path)
            m = Mod("mt")
            up = m.action("shift_up", default=Pad.RB, key=Key["2"])
            self.assertEqual(up.bindings, "PAD_Y")
            self.assertTrue(up.rebind("PAD_X+PAD_Y"))
            self.assertTrue(rt.backend.input.save())
            with open(path, encoding="utf-8") as f:
                self.assertIn("mt.shift_up = PAD_X+PAD_Y\n", f.read())
            m.stop()


class TestClaims(unittest.TestCase):
    def test_disable_fallback_with_sticky_release(self):
        e = E.Engine()
        e.ini_parse("[claim_actions]\nPAD_RB = INPUT_A, INPUT_B\nKEY_2 = INPUT_B\n")
        _, up, _ = e.register("t.up", E.DIGITAL, "PAD_RB, KEY_2")
        f = Frames(e).tick()
        self.assertEqual(e.claim_disables(), [])
        e.claim_set(up, True)
        f.tick()
        self.assertEqual(e.claim_disables(), [E.joaat("INPUT_A"), E.joaat("INPUT_B")])
        f.tick(raw(PadBit.RB))
        e.claim_disables()
        e.claim_set(up, False)
        f.tick(raw(PadBit.RB))
        self.assertEqual(e.claim_disables(), [E.joaat("INPUT_A"), E.joaat("INPUT_B")])   # still held: still out
        f.tick()
        self.assertEqual(e.claim_disables(), [])

    def test_page_words(self):
        e = E.Engine()
        _, up, _ = e.register("t.up", E.DIGITAL, "PAD_RB, KEY_2")
        _, cl, _ = e.register("t.cl", E.ANALOG, "PAD_LT, PAD_LS_UP")
        f = Frames(e).tick()
        e.claim_set(up, True)
        e.claim_set(cl, True)
        f.tick()
        self.assertTrue(e.page_claims())
        self.assertEqual((e.pc_buttons, e.pc_flags, e.pc_keys), (0x800, E.PAGE_CLAIM_LT, {ord("2")}))  # stick: no field
        e.claim_set(up, False)
        e.claim_set(cl, False)
        f.tick(raw(PadBit.RB, lt=0.5, keys=[ord("2")]))
        e.page_claims()
        self.assertEqual((e.pc_buttons, e.pc_flags, e.pc_keys), (0x800, E.PAGE_CLAIM_LT, {ord("2")}))  # sticky
        f.tick(raw(lt=0.5))
        e.page_claims()
        self.assertEqual((e.pc_buttons, e.pc_flags, e.pc_keys), (0, E.PAGE_CLAIM_LT, set()))
        e.claim_set(up, True)
        f.tick(raw(PadBit.RB), E.GATE_UNFOCUSED)
        self.assertFalse(e.page_claims())                            # gated: everything cleared

    def test_page_writer_heartbeat(self):
        rt, _ = fresh()
        b = rt.backend
        b.input_event("larp_page", True)
        _, up, _ = b.input.engine.register("t.up", E.DIGITAL, "PAD_RB")
        b.step(16)
        self.assertEqual((b.input.page.claim_heartbeat, b.input.page.claim_buttons), (0, 0))
        b.input.claim(up, True)
        b.step(16)
        b.step(16)
        self.assertEqual((b.input.page.claim_heartbeat, b.input.page.claim_buttons), (2, 0x800))
        b.input.claim(up, False)
        b.step(16)
        b.step(16)
        self.assertEqual((b.input.page.claim_heartbeat, b.input.page.claim_buttons), (2, 0))
        self.assertEqual(b.input.caps(), E.CAP_CLAIM_PAGE | E.CAP_INJECT)


class TestHostKeymapAndTaps(unittest.TestCase):
    """Input ABI 1.2 on page extension 2 (docs/larp_input_page_v2.md): claim_flags bit 2 and keys_pressed."""

    def test_engine_flag_follows_the_gate(self):
        e = E.Engine()
        f = Frames(e).tick()
        self.assertEqual(e.keymap_set("kb", True), E.OK)
        self.assertEqual(e.keymap_set("kb", True), E.OK)                   # again: no change
        self.assertEqual((e.keymap_held(), e.keymap_held("kb"), e.keymap_held("x")), (1, 1, 0))
        self.assertEqual(e.keymap_set("Bad Name", True), E.E_INVALID_ARG)
        for i in range(E.MAX_KEYMAP_HOLDS - 1):
            self.assertEqual(e.keymap_set(f"k{i}", True), E.OK)
        self.assertEqual(e.keymap_set("one.more", True), E.E_INTERNAL)
        for i in range(E.MAX_KEYMAP_HOLDS - 1):
            e.keymap_set(f"k{i}", False)
        f.tick()
        self.assertTrue(e.page_claims())
        self.assertEqual(e.pc_flags, E.PAGE_HOST_KEYMAP_OFF)
        e.modal_set("menu", True)                                           # the modal does not suspend it
        f.tick()
        e.page_claims()
        self.assertEqual(e.pc_flags, E.PAGE_HOST_KEYMAP_OFF)
        e.modal_set("menu", False)
        f.tick(gate=E.GATE_MENU)                                            # nor the overlay menu
        e.page_claims()
        self.assertEqual(e.pc_flags, E.PAGE_HOST_KEYMAP_OFF)
        for g in (E.GATE_UNFOCUSED, E.GATE_STOPPED):                        # focus loss and stop drop it
            f.tick(gate=g)
            self.assertFalse(e.page_claims())
        e.unregister_owner(None)                                            # a plugin's holds end with it
        self.assertEqual(e.keymap_held(), 0)

    def test_page_extension_1_never_gets_bit_2(self):
        rt, _ = fresh()
        b = rt.backend
        b.input_event("larp_page", True)
        self.assertEqual(b.input.caps() & (E.CAP_HOST_KEYMAP | E.CAP_KEY_TAPS), 0)
        b.input.host_keymap("kb", True)
        b.step(16)
        self.assertEqual((b.input.page.claim_flags, b.input.page.claim_heartbeat), (0, 0))
        b.page_version(2)
        self.assertEqual(b.input.caps() & (E.CAP_HOST_KEYMAP | E.CAP_KEY_TAPS), E.CAP_HOST_KEYMAP | E.CAP_KEY_TAPS)
        b.step(16)
        b.step(16)
        self.assertEqual((b.input.page.claim_flags, b.input.page.claim_heartbeat), (E.PAGE_HOST_KEYMAP_OFF, 2))
        b.input.host_keymap("kb", False)
        b.step(16)
        b.step(16)
        self.assertEqual((b.input.page.claim_flags, b.input.page.claim_heartbeat), (0, 2))

    def test_a_tap_reads_down_for_one_frame(self):
        rt, _ = fresh()
        b = rt.backend
        b.input_event("larp_page", True)
        b.page_version(2)
        _, g, _ = b.input.engine.register("t.g", E.DIGITAL, "KEY_0x47")
        b.step(16)
        b.page_tap(ord("G"))
        b.page_tap(0x01)                                                    # a mouse button: ignored
        s = b.input.state(g)
        self.assertTrue(s.just_pressed and s.pressed)
        self.assertFalse(b.input.key(0x01))
        b.step(16)
        s = b.input.state(g)
        self.assertTrue(s.just_released and not s.pressed)
        b.step(16)
        b.input_event("focus", False)
        b.page_tap(ord("G"))
        self.assertFalse(b.input.state(g).pressed)                          # gated: taken and dropped
        b.step(16)
        b.input_event("focus", True)
        self.assertFalse(b.input.state(g).pressed)                          # not replayed


class TestInject(unittest.TestCase):
    def test_combine_and_expiry(self):
        e = E.Engine()
        f = Frames(e).tick()
        self.assertEqual(e.inject_set("one", E.Pad(buttons=PadBit.A, rt=0.5, lx=-0.25)), 0)
        self.assertEqual(e.inject_set("two", E.Pad(buttons=PadBit.LB, rt=0.75, lx=0.2)), 0)
        self.assertEqual(e.inject_set("Bad Name", E.Pad()), E.E_INVALID_ARG)
        active, p = e.inject_combined()
        self.assertTrue(active)
        self.assertEqual((p.buttons, p.rt, p.lx), (PadBit.A | PadBit.LB, 0.75, -0.25))
        f.tick()
        self.assertTrue(e.inject_combined()[0])      # set last tick: still live
        f.tick()
        self.assertFalse(e.inject_combined()[0])     # not renewed: gone
        e.inject_set("one", E.Pad(rt=float("nan"), lt=3.0))
        self.assertEqual((e.injectors["one"][0].rt, e.injectors["one"][0].lt), (0.0, 1.0))

    def test_mod_inject_reaches_the_page(self):
        rt, sched = fresh()
        b = rt.backend
        m = Mod("k")
        results = []

        @m.loop
        def feed():
            results.append(m.inject(buttons=PadBit.A, rt=0.5))
        scenario.drive(sched, b, 48)
        self.assertEqual(set(results), {False})       # no page: unavailable
        b.input_event("larp_page", True)
        scenario.drive(sched, b, 48)
        self.assertTrue(results[-1])
        page = b.input.page
        self.assertEqual((page.inject_buttons, page.inject_axes[1], page.inject_seq % 2, page.inject_slot), (0x4, 0.5, 0, 0))
        m.stop()
        seq = page.inject_seq
        b.step(16)
        b.step(16)
        self.assertEqual(page.inject_buttons, 0)
        self.assertGreater(page.inject_seq, seq)


class TestTriggers(unittest.TestCase):
    """Same cases as sdk/luau/tests/actions_test.luau."""

    def run_downs(self, tr, downs):
        from gta6mod.game.actions import Triggers  # noqa: F401
        was, start, out = False, 0, []
        for i, d in enumerate(downs):
            now = i * FRAME
            jp, jr = d and not was, (not d) and was
            if jp:
                start = now
            held = now - start if d or jr else 0
            out += [f"{now}:{t.fn}" for t in tr.poll(lambda _id: (d, jp, jr, held), now)]
            was = d
        return out

    def test_cases(self):
        from gta6mod.game.actions import Triggers
        tr = Triggers()
        tr.add("press", 1, "p")
        tr.add("release", 1, "r")
        self.assertEqual(self.run_downs(tr, [False, True, True, False, False]), ["16:p", "48:r"])
        tr = Triggers()
        tr.add("release", 1, "tap", 32)
        self.assertEqual(self.run_downs(tr, [False, True, True, False, True, True, True, True, False]), ["48:tap"])
        tr = Triggers()
        tr.add("hold", 1, "h", 48)
        tr.add("hold", 1, "r", 32, 32)
        self.assertEqual(self.run_downs(tr, [False] + [True] * 8 + [False]), ["48:r", "64:h", "80:r", "112:r"])
        tr = Triggers()
        tr.add("press", 1, "p").busy = True
        self.assertEqual(self.run_downs(tr, [False, True, False, True]), [])
        for args in [("hold", 1, "x"), ("spin", 1, "x"), ("hold", 1, "x", 10, 0)]:
            with self.assertRaises(ValueError):
                Triggers().add(*args)


class TestMod(unittest.TestCase):
    def run_example(self, ms, **events):
        rt, sched = fresh()
        evs = [scenario.parse(k, s) for k, specs in events.items() for s in specs]
        ns = runpy.run_path(os.path.join(EXAMPLES, "manual_shift_input.py"), run_name="__gta6mod__")
        scenario.drive(sched, rt.backend, ms, evs)
        self.assertEqual([s.name for s in sched.scripts if s.error], [])
        return rt.backend, [f"[{lvl}] {src}: {msg}" for lvl, src, msg in rt.backend.logs], ns

    def test_example(self):
        # the same scenario and lines as the Luau twin (luau/build.cmd, CMakeLists.txt)
        _, logs, _ = self.run_example(3500, press=["PAD_RB@496", "KEY_2@1008", "PAD_LB@1504", "KEY_1@2000",
                                                   "PAD_A@2496+300", "PAD_RB@3104"], focus=["0@3008", "1@3200"])
        self.assertEqual(logs, ["[INFO] mt: input: claiming unavailable (no LarpCity input page)",
                                "[INFO] mt: gear up: N -> 1", "[INFO] mt: gear up: 1 -> 2",
                                "[INFO] mt: gear down: 2 -> 1", "[INFO] mt: gear down: 1 -> N",
                                "[INFO] mt: clutch in (1.00)", "[INFO] mt: clutch out after 304 ms"])

    def test_example_menu_gate_and_analog_clutch(self):
        rt, sched = fresh()
        b = rt.backend
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "gta6mod_input.ini")
            with open(path, "w", encoding="utf-8") as f:
                f.write("[bindings]\nmt.clutch = PAD_LT>0.25, KEY_3\n")
            b.input_config(path)
            runpy.run_path(os.path.join(EXAMPLES, "manual_shift_input.py"), run_name="__gta6mod__")
            evs = [scenario.parse("input_menu", "1@96"), scenario.parse("press", "PAD_RB@112"),
                   scenario.parse("input_menu", "0@160"), scenario.parse("axis", "PAD_LT=0:1@496+160"),
                   scenario.parse("axis", "PAD_LT=0@800")]
            scenario.drive(sched, b, 1000, evs)
        msgs = [m for _, _, m in b.logs]
        self.assertNotIn("gear up: N -> 1", msgs)          # RB while the overlay menu had the input
        self.assertIn("clutch in (0.30)", msgs)             # 0.25 crossed on the tick at 544 (0.30)
        self.assertIn("clutch out after 256 ms", msgs)      # 544 -> 800

    def test_claim_while_in_a_vehicle_with_the_page(self):
        rt, sched = fresh()
        b = rt.backend
        b.input_event("larp_page", True)
        runpy.run_path(os.path.join(EXAMPLES, "manual_shift_input.py"), run_name="__gta6mod__")
        scenario.drive(sched, b, 96)
        self.assertEqual(b.input.page.claim_buttons, 0)    # on foot: nothing claimed
        veh = b.world.spawn("vehicle", 1, b.player.pos)
        b.player.vehicle = veh
        scenario.drive(sched, b, 96)
        page = b.input.page
        self.assertEqual(page.claim_buttons, 0x800 | 0x400 | 0x4)   # RB, LB, A (GameInput bits)
        self.assertEqual(page.claim_keys, {ord("1"), ord("2"), ord("3")})
        self.assertGreater(page.claim_heartbeat, 0)
        msgs = [m for _, _, m in b.logs]
        self.assertIn("input: claiming available", msgs)
        script.shutdown()                                    # the stop event: claims released
        b.step(16)
        self.assertEqual((page.claim_buttons, page.claim_keys), (0, set()))
        self.assertEqual(b.input.engine.find("mt.shift_up"), 0)      # unregistered with the mod

    def test_mod_modal(self):
        rt, sched = fresh()
        b = rt.backend
        menu, other = Mod("menu"), Mod("other")
        nav, up = menu.action("nav", default=Pad.RB), other.action("up", default=Pad.RB)
        seen = []

        @menu.loop
        def rec():
            seen.append((b.now_ms(), nav.pressed, up.pressed, b.input.frame()["gate"]))
        self.assertTrue(menu.modal(True))
        scenario.drive(sched, b, 200, [scenario.parse("press", "PAD_RB@96+64")])
        self.assertTrue(any(n and not u for _, n, u, _ in seen), seen)
        self.assertFalse(any(u for _, _, u, _ in seen))
        self.assertTrue(all(g & 0x8 for *_, g in seen[1:]))
        self.assertEqual(b.input.modal_held("menu"), 1)
        menu.stop()                                         # the modal goes with the mod
        self.assertEqual(b.input.modal_held(), 0)
        other.stop()

    def test_no_input_layer(self):
        from gta6mod.input import InputError
        rt, _ = fresh()
        rt.backend.input = None
        with self.assertRaises(InputError):
            Mod("x").action("a", default=Pad.A)


@unittest.skipUnless(mock_has_input(MOCK_DLL), "build an API 0.5 gta6mod_mock.dll first (sdk/luau/build.cmd)")
class TestParityWithTheCEngine(unittest.TestCase):
    """One scenario through PyInput (pure Python) and CInput over gta6mod_mock.dll: the same states every tick and the
    same page words."""

    SCRIPT = [("press", "PAD_LB@96+64"), ("press", "PAD_RB@128+96"), ("press", "KEY_2@320"), ("axis", "PAD_LT=0:1@400+96"),
              ("focus", "0@480"), ("focus", "1@560"), ("press", "PAD_A@600+32"), ("input_menu", "1@640"),
              ("input_menu", "0@672")]

    def trace(self, rt, sched):
        b = rt.backend
        b.input_event("larp_page", True)
        b.page_version(2)
        m = Mod("p")
        acts = [m.action("up", default=Pad.RB, key=Key["2"]), m.action("chord", bindings="PAD_LB+PAD_RB"),
                m.action("clutch", default=Pad.LT.at(0.3), analog=True), m.action("a", default=Pad.A)]
        t0 = b.now_ms()   # the C mock's clock keeps running across tests in this process: times relative to here
        m.claim(acts[0], acts[2], when=lambda: 300 <= b.now_ms() - t0 < 560)
        out = []

        @m.loop
        def record():
            st = [b.input.state(a.id) for a in acts]
            out.append((b.now_ms() - t0, tuple((s.pressed, s.just_pressed, s.just_released, round(s.value, 4), s.held_ms)
                                               for s in st), b.input.frame()["gate"], b.input.modal_held(),
                        self.page_words(b)[1]))   # claim_flags as written after the last tick
            if 100 <= b.now_ms() - t0 < 200:
                m.inject(buttons=PadBit.X, lt=0.25)
            b.input.modal("menu", 192 <= b.now_ms() - t0 < 256)   # input ABI 1.1: another owner's modal
            b.input.host_keymap("kb", 224 <= b.now_ms() - t0 < 520)   # input ABI 1.2: across the modal and focus loss
            if b.now_ms() - t0 == 336:
                b.page_tap(ord("2"))   # extension 2: KEY_2 tapped between two snapshots (it is held from 320 anyway)
            if b.now_ms() - t0 == 688:
                b.page_tap(ord("2"))   # a lone tap: one frame down
        scenario.drive(sched, b, 720, [scenario.parse(k, s) for k, s in self.SCRIPT])
        m.stop()
        return out

    def page_words(self, b):
        if hasattr(b, "page_ptr"):
            base = b.page_ptr()
            u = lambda off: ctypes.c_uint32.from_address(base + off).value  # noqa: E731
            keys = {i for i in range(256) if u(0x80 + 4 * (i // 32)) >> (i % 32) & 1}
            return u(0x48), u(0x50), keys, u(0x4C), u(0xC0), u(0xC4)
        p = b.input.page
        return p.claim_buttons, p.claim_flags, p.claim_keys, p.claim_heartbeat, p.inject_seq, p.inject_buttons

    def test_same_trace_and_page(self):
        rt, sched = fresh()
        py = self.trace(rt, sched)
        py_page = self.page_words(rt.backend)
        rt = runtime.use_cabi(MOCK_DLL)
        rt.backend.input_reset()
        sched = script.reset()
        c = self.trace(rt, sched)
        c_page = self.page_words(rt.backend)
        rt.backend.input_reset()
        self.assertEqual(len(py), len(c))
        for a, b in zip(py, c):
            self.assertEqual(a, b)
        self.assertEqual(py_page, c_page)

    def test_struct_sizes(self):
        from gta6mod.input import G6InputActionDesc, G6InputActionState, G6InputApi, G6InputFrame, G6PadState
        # the same numbers as the static_asserts in sdk/tests/c/headers_check.cpp
        self.assertEqual([ctypes.sizeof(t) for t in (G6PadState, G6InputActionDesc, G6InputActionState, G6InputFrame)],
                         [40, 32, 40, 32])
        self.assertEqual(ctypes.sizeof(G6InputApi), 8 + 18 * 8)   # input ABI 1.2
        from gta6mod.input import INPUT_API_SIZE_1_0, INPUT_API_SIZE_1_1
        self.assertEqual(INPUT_API_SIZE_1_0, 8 + 14 * 8)
        self.assertEqual(INPUT_API_SIZE_1_1, 8 + 16 * 8)

    def test_table_sizes_match_the_header(self):
        from gta6mod.input import G6InputApi
        from gta6mod.runtime.cabi import CAbiBackend, G6HostApi
        b = CAbiBackend(MOCK_DLL)
        self.assertEqual(b.api.size, ctypes.sizeof(G6HostApi))        # the C sizeof
        self.assertGreaterEqual(b.api.version_minor, 5)   # 0.6 appends the vehicle tables after input, 0.7 the draw layer
        self.assertEqual(b.input.t.size, ctypes.sizeof(G6InputApi))


if __name__ == "__main__":
    unittest.main()
