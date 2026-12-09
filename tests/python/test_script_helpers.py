"""Helpers for the natives named or retyped after the script layer (findings/phase5/32, 34, 36, 38) on the mock
world: the entity registry, 2D drawing, ui.objective_displayed, SET_PLAYER_WANTED_LEVEL, the hashed-name natives and
relationship groups. Offline only: nothing here says the game behaves this way (every helper is unverified live).

    python -m unittest discover -s sdk/tests/python -p test_script_helpers.py -v
"""
import os
import re
import sys
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import runtime, scenario, script, ui  # noqa: E402
from gta6mod import natives as N  # noqa: E402
from gta6mod.game import (Entity, Ped, Vector3, Vehicle, decor, draw, hash_of, joaat, names, player,  # noqa: E402
                          registry, wait, world)
from gta6mod.runtime.marshal import entity_slots  # noqa: E402

LUAU_SCENARIO = os.path.join(SDK, "luau", "tests", "scenarios", "script_helpers.luau")

# The mock lines the scenario produces, in order (Luau: sdk/luau/tests/scenarios/script_helpers.luau).
SCENARIO_MOCK_LINES = [
    "draw rect 0.500 0.080 0.320 0.050 heading 0.0 rgba 0 0 0 160 p0 -1",
    "draw rect 0.250 0.750 0.100 0.200 heading 45.0 rgba 255 0 10 255 p0 -1",
    "draw sprite 0x1 0x2 0.100 0.200 0.300 0.400 heading 0.0 rgba 255 255 255 128 uv 0.000 0.000 1.000 0.500",
    "objective shown: Hold the line (200 ms)",
    "objective cleared",
    "objective shown: Forever (-1 ms)",
    "objective cleared",
    "blackboard hash on 0x100: 0x9f361a6c = 0x1081ee65 (remove timer -1)",
    "decor string on 0x100: 0xbe70acad = 0x88f29488",
    "task react 0x100: to 0x2001 at 1.0 2.0 3.0 reaction 0x88ff21d9 p6 0.50 p7 1.50 p8 2",
    "relationship group added 0xd06c2511",
    "relationship group removed 0xd06c2511",
]


def fresh():
    rt = runtime.use_mock(quiet=True)
    return rt, script.reset()


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def mock_lines(backend):
    return [msg for _lvl, src, msg in backend.logs if src == "mock"]


class Base(unittest.TestCase):
    def setUp(self):
        self.rt, self.sched = fresh()
        self.mock = self.rt.backend

    def run_script(self, gen_fn, ms=1500):
        self.sched.add("t", gen_fn)
        scenario.drive(self.sched, self.mock, ms)
        self.assertEqual([s.name for s in self.sched.scripts if s.error], [])


class TestHashOf(unittest.TestCase):
    def test_names_and_numbers(self):
        self.assertEqual(hash_of("adder"), 0xB779A091)
        self.assertEqual(hash_of("ADDER"), joaat("adder"))  # GET_HASH_KEY lower-cases
        self.assertEqual(hash_of(0x1_B779A091), 0xB779A091)
        self.assertEqual(hash_of(-1), 0xFFFFFFFF)
        for bad in (None, 1.5, True, b"adder"):
            with self.assertRaises(TypeError):
                hash_of(bad)


class TestRegistry(Base):
    def test_typed_lookups(self):
        ped = registry.ped(0xA001)
        self.assertIsInstance(ped, Ped)
        self.assertTrue(ped.exists)
        self.assertEqual(ped.position, Vector3())
        self.assertIsInstance(registry.vehicle(0xA002), Vehicle)
        self.assertIsInstance(registry.train(0xA006), Vehicle)
        for fn, i in ((registry.prop, 0xA003), (registry.pickup, 0xA004), (registry.weapon_pickup, 0xA005)):
            e = fn(i)
            self.assertIs(type(e), Entity)
            self.assertEqual(self.mock.world.entities[e.handle].kind, "object")

    def test_type_mismatch_and_unknown_ids_are_none(self):
        self.assertIsNone(registry.ped(0xA002))       # a vehicle member: the typed builder returns null
        self.assertIsNone(registry.vehicle(0xA006))   # a train is not a vehicle member
        self.assertIsNone(registry.pickup(0xA005))    # a weapon pickup is not a pickup member
        self.assertIsNone(registry.perschar_ped(0xA001))
        self.assertIsNone(registry.ped(1))
        self.assertIsNone(registry.ped(0))
        self.assertIsNone(registry.volume(0xA001))    # -1
        self.assertIsNone(registry.perschar(0xA001))
        self.assertIsNone(registry.scenario_point(0))

    def test_perschar(self):
        self.assertEqual(registry.ped(0xA007), registry.perschar_ped(0xA007))  # the ped lookup takes a perschar
        pc = registry.perschar(0xA007)
        self.assertEqual(entity_slots(pc), [0x9C00000000000000 | 0xA007, 0x9C9C])
        self.assertEqual(registry.volume(0xA008), 8)
        self.assertEqual(registry.scenario_point(5), (0x5C5C << 64) | 0x5C00000000000005)

    def test_entities_are_created_once_and_not_script_owned(self):
        a, b = registry.ped(0xA001), registry.ped(0xA001)
        self.assertEqual(a, b)
        self.assertFalse(self.mock.world.entities[a.handle].script_owned)
        a.delete()  # not the script's: the game clears the handle, the entity stays
        self.assertIn(b.handle, self.mock.world.entities)

    def test_id_is_an_int_only(self):
        for bad in ("player", 1.0, None, True):
            with self.assertRaises(TypeError):
                registry.ped(bad)
        registry.vehicle(0x1_0000A002)  # masked to 32 bits like the native's 'u' slot
        self.assertEqual(self.mock.calls[-1], (0x756CD37D14B03371, [0xA002]))

    def test_uses_the_named_natives(self):
        for raw in ("_GET_REGISTERED_PED", "_GET_REGISTERED_VEHICLE", "_GET_REGISTERED_PERSCHAR_PED",
                    "_GET_REGISTERED_PERSCHAR", "_GET_REGISTERED_PROP", "_GET_REGISTERED_PICKUP",
                    "_GET_REGISTERED_WEAPON_PICKUP", "_GET_REGISTERED_TRAIN", "_GET_REGISTERED_VOLUME",
                    "_GET_REGISTERED_SCENARIO_POINT"):
            self.assertIn(f"UNKNOWN.{raw}", names.RAW_TO_CLEAN)


class TestDraw(Base):
    def test_rect_slots_and_log(self):
        draw.rect(0.5, 0.08, 0.32, 0.05, (0, 0, 0, 160))
        h, slots = self.mock.calls[-1]
        self.assertEqual(h, 0x2A73138A3AA3F3CC)
        self.assertEqual(len(slots), 10)  # 'ifffffiiii'
        self.assertEqual(slots[0], 0xFFFFFFFFFFFFFFFF)   # p0 default -1 (a plain rectangle; finding 41), sign-extended
        draw.rect(0.5, 0.08, 0.32, 0.05, (0, 0, 0, 160))  # unchanged: one line
        draw.rect(0.25, 0.75, 0.1, 0.2, (300, -5, 10), heading=45, p0=-1)
        self.assertEqual(mock_lines(self.mock), SCENARIO_MOCK_LINES[:2])

    def test_sprite(self):
        draw.sprite_with_uv(1, 2, 0.1, 0.2, 0.3, 0.4, (255, 255, 255, 128), (0, 0, 1, 0.5))
        h, slots = self.mock.calls[-1]
        self.assertEqual((h, len(slots)), (0x5D318F9A72B2464F, 15))
        self.assertEqual(mock_lines(self.mock), [SCENARIO_MOCK_LINES[2]])
        draw.sprite_with_uv(-1, 0, 0, 0, 1, 1, (1, 2, 3), (0, 0, 1, 1))
        self.assertEqual(self.mock.calls[-1][1][0], 0xFFFFFFFFFFFFFFFF)  # a raw 64-bit value, passed unchanged

    def test_bad_arguments(self):
        with self.assertRaises(ValueError):
            draw.rect(0, 0, 1, 1, (1, 2))
        with self.assertRaises(ValueError):
            draw.sprite_with_uv(1, 2, 0, 0, 1, 1, (1, 2, 3), (0, 0, 1))

    def test_refused_inside_a_frame(self):
        """Natives fail on the render thread; the mock refuses them while a UI frame runs."""
        from gta6mod.runtime.backend import NativeError
        self.mock.ui.in_frame = True
        try:
            with self.assertRaises(NativeError):
                draw.rect(0, 0, 1, 1, (1, 2, 3))
        finally:
            self.mock.ui.in_frame = False


class TestObjectiveDisplayed(Base):
    def test_time_runs_out_and_clear(self):
        seen = []

        def body():
            seen.append(ui.objective_displayed())
            ui.objective("Hold the line", 200)
            seen.append(ui.objective_displayed())
            yield wait(100)
            seen.append(ui.objective_displayed())
            yield wait(150)
            seen.append(ui.objective_displayed())
            ui.objective("Forever", -1)
            yield wait(300)
            seen.append(ui.objective_displayed())
            ui.clear_objective()
            seen.append(ui.objective_displayed())
        self.run_script(body)
        self.assertEqual(seen, [False, True, True, False, True, False])

    def test_display_time_without_the_helper_clear(self):
        """The game's own countdown: PRINT(ms) alone turns it off after ms, the text stays cached."""
        N.UILOG._UILOG_SET_CACHED_OBJECTIVE("raw")
        N.UILOG._UILOG_PRINT_CACHED_OBJECTIVE(100)
        self.assertTrue(ui.objective_displayed())
        scenario.drive(self.sched, self.mock, 112)
        self.assertFalse(ui.objective_displayed())
        self.assertEqual(self.mock.world.objective_text, "raw")

    def test_set_while_displayed_reshows_for_7500(self):
        """findings 35 §5: SET while the flag is set re-shows the objective with 7500."""
        N.UILOG._UILOG_SET_CACHED_OBJECTIVE("a")
        N.UILOG._UILOG_PRINT_CACHED_OBJECTIVE(100)
        N.UILOG._UILOG_SET_CACHED_OBJECTIVE("b")
        self.assertEqual(self.mock.world.objective_until, 7500)
        scenario.drive(self.sched, self.mock, 1000)
        self.assertTrue(ui.objective_displayed())

    def test_empty_text_is_never_displayed(self):
        N.UILOG._UILOG_PRINT_CACHED_OBJECTIVE(1000)
        self.assertFalse(ui.objective_displayed())


class TestPlayerAndHashedNames(Base):
    def test_set_wanted_passes_the_player_ped(self):
        player.set_wanted(4)
        self.assertEqual(self.mock.calls[-1], (0xC827D3A0773681A1, entity_slots(self.mock.player_ped) + [4]))
        self.assertEqual(player.wanted_level(), 4)
        player.set_wanted(0)
        self.assertEqual(player.wanted_level(), 0)

    def test_blackboard_hash(self):
        ped = player.ped()
        ped.set_blackboard_hash("mood", 0x1081EE65, -1)
        ped.set_blackboard_hash(0x9F361A6C, "angry", 5)  # same variable: replaced
        self.assertEqual(self.mock.world.blackboard, {(0x100, joaat("mood")): (joaat("angry"), 5)})
        h, slots = self.mock.calls[-1]
        self.assertEqual((h, slots[2:]), (0xA762C9D6CF165E0D, [joaat("mood"), joaat("angry"), 5]))

    def test_decor(self):
        ped = player.ped()
        self.assertFalse(ped.decor_set_string("g6_tag", "on"))
        decor.register("g6_tag", 3)
        self.assertFalse(ped.decor_set_string("g6_tag", "on"))  # the handler stores only into a type-4 entry
        decor.register("g6_tag", 4)
        self.assertTrue(ped.decor_set_string("g6_tag", "on"))
        self.assertEqual(self.mock.world.decors, {(0x100, joaat("g6_tag")): joaat("on")})
        self.assertFalse(Entity(0x999).decor_set_string("g6_tag", "on"))  # no such entity

    def test_task_react_slots(self):
        player.ped().task_react(None, (1, 2, 3), "react_flee", 0.5, 1.5, 2)
        h, slots = self.mock.calls[-1]
        self.assertEqual(h, 0xC4C32C31920E1B70)
        self.assertEqual(len(slots), 10)  # 'eewuffi': 2 + 2 + 2 + 1 + 1 + 1 + 1
        self.assertEqual(slots[2:4], [0, 0])  # None: a null handle
        self.assertEqual(slots[6], joaat("react_flee"))
        self.assertEqual(mock_lines(self.mock), ["task react 0x100: to 0x0 at 1.0 2.0 3.0 reaction 0x88ff21d9 "
                                                 "p6 0.50 p7 1.50 p8 2"])

    def test_relationship_groups(self):
        g = world.add_relationship_group("g6_group")
        self.assertEqual(g, joaat("g6_group"))  # > 0x7FFFFFFF: the 'I' out-param is masked back to a Hash
        self.assertGreater(g, 0x7FFFFFFF)
        self.assertIsNone(world.add_relationship_group(0))
        world.remove_relationship_group(g)
        self.assertEqual(self.mock.world.relationship_groups, set())
        self.assertEqual(mock_lines(self.mock), SCENARIO_MOCK_LINES[-2:])


class TestScenarioParity(Base):
    """The Luau scenario's calls, in its order; the mock lines must be the ones its runner flags expect."""

    def scenario(self):
        r = registry
        self.assertEqual(hash_of("adder"), 0xB779A091)
        ped = r.ped(0xA001)
        self.assertTrue(ped is not None and r.ped(0xA002) is None)
        self.assertEqual(r.perschar_ped(0xA007), r.ped(0xA007))
        draw.rect(0.5, 0.08, 0.32, 0.05, (0, 0, 0, 160))
        draw.rect(0.5, 0.08, 0.32, 0.05, (0, 0, 0, 160))
        draw.rect(0.25, 0.75, 0.1, 0.2, (300, -5, 10), 45, -1)
        draw.sprite_with_uv(1, 2, 0.1, 0.2, 0.3, 0.4, (255, 255, 255, 128), (0, 0, 1, 0.5))
        self.assertFalse(ui.objective_displayed())
        ui.objective("Hold the line", 200)
        yield wait(100)
        yield wait(150)
        self.assertFalse(ui.objective_displayed())
        ui.objective("Forever", -1)
        yield wait(300)
        ui.clear_objective()
        player.set_wanted(3)
        player.set_wanted(0)
        me = player.ped()
        me.set_blackboard_hash("mood", "angry", -1)
        self.assertFalse(me.decor_set_string("g6_tag", "on"))
        decor.register("g6_tag", 4)
        self.assertTrue(me.decor_set_string("g6_tag", "on"))
        me.task_react(ped, Vector3(1, 2, 3), "react_flee", 0.5, 1.5, 2)
        group = world.add_relationship_group("g6_group")
        self.assertIsNone(world.add_relationship_group(0))
        world.remove_relationship_group(group)

    def test_same_mock_lines_as_the_luau_scenario(self):
        self.run_script(self.scenario)
        self.assertEqual(mock_lines(self.mock), SCENARIO_MOCK_LINES)
        header = read(LUAU_SCENARIO).split("\nlocal ", 1)[0]
        luau_expect = re.findall(r'--expect-log "([^"]+)"', header)
        self.assertEqual(luau_expect[-1], "PASS script_helpers")
        self.assertEqual(luau_expect[:-1], list(dict.fromkeys(SCENARIO_MOCK_LINES)))

    def test_runner_flags_match_the_header(self):
        """build.cmd and CMake run the scenario with the header's --expect-log lines."""
        header = read(LUAU_SCENARIO).split("\nlocal ", 1)[0]
        want = re.findall(r'--expect-log "([^"]+)"', header)
        for path, marker in ((os.path.join(SDK, "luau", "build.cmd"), "script_helpers.luau"),
                             (os.path.join(SDK, "CMakeLists.txt"), "script_helpers.luau")):
            text = read(path)
            rest = text[text.index(marker):]
            end = "\n  add_test(" if path.endswith(".txt") else "\n"  # CMake: the add_test spans lines
            line = rest.split(end, 1)[0]
            self.assertEqual(re.findall(r'--expect-log "([^"]+)"', line), want, path)


if __name__ == "__main__":
    unittest.main()
