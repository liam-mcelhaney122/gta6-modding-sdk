"""Offline mock backend: a tiny fake world so mods can run and be tested now.

It implements the seed natives from docs (GTA V semantics) and the observed
GTA VI hashes the script layer uses, on an in-memory world: one player ped,
spawnable vehicles, models that "load" after a few frames, wanted level,
waypoint, ground probe, clock, and a game clock driven by ``step()``. The exact
semantics are in sdk/docs/script_layer.md ("Mock world") and are shared with the
C mock world (runtime/src/mock_world.cpp, used by g6_luau_runner and g6_python_test). It is not a simulation of GTA VI. It
exists to exercise the binding/marshalling/scheduling stack and to give mod
authors something to unit-test against.
"""
from __future__ import annotations

import ctypes
import math
from dataclasses import dataclass, field
from typing import Callable

from ..joaat import joaat
from ..model_key import model_key
from ..types import Vector3
from .backend import G6_E_NOT_ON_SCRIPT_THREAD, G6_E_UNKNOWN_NATIVE, Backend, BuildInfo, NativeError
from ..draw import PyDraw
from ..input import PyInput
from ..inventory import PyInventory
from ..vehicle import PyVehicle
from ..ui_apps import PyUiApps
from .mock_ui import MockUi
from . import mock_race
from .marshal import (MASK64, ScriptObjects, Vec3Packed, float_slot, read_entity_ptr, read_script_string,
                      read_script_text,
                      slot_float, slot_int,
                      slot_str, slots_entity, slots_vec3, vec3_packed_slots, write_entity_ptr)

Handler = Callable[["MockBackend", list[int], list[int]], None]

# What a mock handler finds at +0x00 / +0x20 of a script String (the C mock exports its own pair).
MOCK_STRING_TYPE_RECORD = (ctypes.c_uint64 * 17)(0x5354524953545950)
MOCK_STRING_ELEM_RECORD = (ctypes.c_uint64 * 17)(0x4D454C4553545249)

GROUND_Z = 12.0
COLLISION_LOAD_MS = 100
# Mock scenario-point handle halves (sdk/docs/script_layer.md, "Mock world").
MOCK_SCENARIO_LO = 0x5C00000000000000
MOCK_SCENARIO_HI = 0x5C5C
# Mock script entity registry (sdk/docs/script_layer.md, "Mock world"): id -> (type tag, entity handle or value).
# Entities are created on their first lookup; other ids resolve to nothing.
MOCK_REGISTRY = {
    0xA001: ("ped", 0x2001), 0xA002: ("vehicle", 0x2002), 0xA003: ("prop", 0x2003), 0xA004: ("pickup", 0x2004),
    0xA005: ("weaponpickup", 0x2005), 0xA006: ("train", 0x2006), 0xA007: ("perschar", 0x2007),
    0xA008: ("volume", 8),
    # race drivers and their cars (sdk/docs/race.md, "Mock world"): three peds and three vehicles
    0xA101: ("ped", 0x2101), 0xA102: ("ped", 0x2102), 0xA103: ("ped", 0x2103),
    0xA111: ("vehicle", 0x2111), 0xA112: ("vehicle", 0x2112), 0xA113: ("vehicle", 0x2113),
}
MOCK_REGISTRY_KIND = {"ped": "ped", "perschar": "ped", "vehicle": "vehicle", "train": "vehicle",
                      "prop": "object", "pickup": "object", "weaponpickup": "object"}
MOCK_PERSCHAR_LO = 0x9C00000000000000
MOCK_PERSCHAR_HI = 0x9C9C
OBJECTIVE_RESHOW_MS = 7500  # _UILOG_SET_CACHED_OBJECTIVE re-shows a displayed objective with 7500 (findings 35 §5)


@dataclass
class MockEntity:
    handle: int
    kind: str
    model: int
    pos: Vector3
    heading: float = 0.0
    health: int = 200
    max_health: int = 200
    invincible: bool = False
    can_ragdoll: bool = True
    frozen: bool = False
    visible: bool = True
    velocity: Vector3 = field(default_factory=Vector3)
    vehicle: int = 0  # peds: handle of the vehicle they are in
    script_owned: bool = False  # created by a script (mission entity): DELETE_* removes it
    aircraft: bool = False  # a helicopter made by the scenario's "vehicle pilot"

    def forward(self) -> Vector3:
        h = math.radians(self.heading)
        return Vector3(-math.sin(h), math.cos(h), 0.0)

    def right(self) -> Vector3:
        h = math.radians(self.heading)
        return Vector3(math.cos(h), math.sin(h), 0.0)


@dataclass
class MockWorld:
    entities: dict[int, MockEntity] = field(default_factory=dict)
    next_handle: int = 0x100
    loaded_models: dict[int, int] = field(default_factory=dict)  # model key (the full slot) -> ms when loaded
    controls_just_pressed: set[tuple[int, int]] = field(default_factory=set)
    controls_held: dict[tuple[int, int], int] = field(default_factory=dict)  # (pad, action) -> release time
    controls_just_released: set[tuple[int, int]] = field(default_factory=set)
    wanted_level: int = 0
    max_wanted_level: int = 5
    waypoint: Vector3 | None = None
    collision_cells: dict[tuple[int, int], int] = field(default_factory=dict)  # (x, y) -> ms when loaded
    clock_seconds: int = 12 * 3600
    clock_paused: bool = False
    time_scale: float = 1.0
    # _UILOG cached objective (G-087): the text SET copied (the game keeps at most 0x1ff bytes), and every PRINT
    # that showed it as (game ms, text, display ms)
    objective_text: str = ""
    objectives_shown: list[tuple[int, str, int]] = field(default_factory=list)
    objective_flag: bool = False            # +0x535: set by PRINT, cleared by CLEAR (and by the display time)
    objective_until: int | None = None      # game ms the display time runs out; None: PRINT got a negative time
    blackboard: dict[tuple[int, int], tuple[int, int]] = field(default_factory=dict)  # (ped, var) -> (value, timer)
    decor_types: dict[int, int] = field(default_factory=dict)  # DECOR_REGISTER: name -> type
    decors: dict[tuple[int, int], int] = field(default_factory=dict)  # DECOR_SET_STRING: (entity, name) -> value
    relationship_groups: set[int] = field(default_factory=set)
    draw_last: dict[str, str] = field(default_factory=dict)  # "rect" / "sprite" -> the last item logged
    # busy spinner (G-087): slot 8 of the loading-indicator manager; the text the game copied (at most 127 bytes)
    busy_spinner_on: bool = False
    busy_spinner_text: str = ""
    # DATABINDING under ScriptDatastoreRoot (G-121): id -> [parent id, key, kind, value]; kind "container" / "int" /
    # "float" / "bool". datastore_open False: every add returns 0, as the game's adds do while [0x149e24980] is null.
    # A second add of an existing (parent, key) returns the existing id: a MOCK ASSUMPTION (the game's behaviour is
    # not read); gta6mod.datastore never makes one.
    datastore_open: bool = True
    datastore: dict[int, list] = field(default_factory=dict)
    datastore_next_id: int = 1

    def objective_displayed(self, now_ms: int) -> bool:
        return bool(self.objective_text) and self.objective_flag and (
            self.objective_until is None or now_ms < self.objective_until)

    def registered_entity(self, reg_id: int) -> int:
        """The entity of a MOCK_REGISTRY id, created (not script-owned) on first use: at the origin, heading 0,
        model model_key(type tag), health as for spawn()."""
        tag, handle = MOCK_REGISTRY[reg_id]
        if handle not in self.entities:
            kind = MOCK_REGISTRY_KIND[tag]
            hp = 1000 if kind == "vehicle" else 200
            self.entities[handle] = MockEntity(handle, kind, model_key(tag), Vector3(), 0.0, hp, hp)
        return handle

    def spawn(self, kind: str, model: int, pos: Vector3, heading: float = 0.0) -> int:
        h = self.next_handle
        self.next_handle += 1
        hp = 1000 if kind == "vehicle" else 200
        self.entities[h] = MockEntity(h, kind, model, pos, heading, hp, hp)
        return h

    def remove(self, handle: int) -> None:
        self.entities.pop(handle, None)
        for p in self.entities.values():
            if p.vehicle == handle:
                p.vehicle = 0


class MockBackend(Backend):
    accepts_unverified = True

    def __init__(self, model_load_ms: int = 50, quiet: bool = False):
        self.world = MockWorld()
        self.clock_ms = 0
        self.model_load_ms = model_load_ms
        self.quiet = quiet
        self.logs: list[tuple[str, str, str]] = []  # (level, plugin, message)
        self.calls: list[tuple[int, list[int]]] = []
        self.player_ped = self.world.spawn("ped", model_key("player_zero"), Vector3(-1000.0, -2000.0, 15.0))
        self.handlers: dict[int, Handler] = {}
        self.ui = MockUi(self)  # records gta6mod.ui calls; frames run with ui.frame() (scenario.drive does it)
        self.input = PyInput(self)  # gta6mod.input over scripted host state (sdk/docs/input.md, "Offline")
        self.input.in_frame = lambda: self.ui.in_frame
        # gta6mod.vehicle over the mock car (vehicle_sim.py, the twin of runtime/src/g6_vehicle_sim.h)
        self.vehicle = PyVehicle(lambda: self.clock_ms)
        self.scenario_car = 0
        self.scenario_heli = 0
        self.draw = PyDraw(lambda: self.ui.in_frame)  # gta6mod.draw: the C mock's engine in Python (draw_engine.py)
        self.race = mock_race.MockRace()  # waypoint recordings, drive tasks, blips (mock_race.py)
        # gta6mod.inventory: the C mock's fake inventory in Python (balances, two owned cars; sdk/docs/inventory.md)
        self.inventory = PyInventory(lambda: self.player_ped, lambda: self.ui.in_frame)
        # gta6mod.ui_apps over a fake app registry (the C mock's rules; sdk/docs/ui_apps.md "Offline")
        self.ui_apps = PyUiApps(self.log, lambda: self.ui.in_frame)
        self._install_defaults()
        mock_race.install(self)

    # -- Backend ---------------------------------------------------------------
    def invoke(self, native_hash: int, slots: list[int], string_slots: int = 0, text_slots: int = 0) -> list[int]:
        if self.ui.in_frame:  # in-game, frame callbacks run on the render thread, where natives are refused
            raise NativeError(G6_E_NOT_ON_SCRIPT_THREAD, f"0x{native_hash:016X}", "not on the script thread (UI frame)")
        self.calls.append((native_hash, list(slots)))
        h = self.handlers.get(native_hash)
        if h is None:
            raise NativeError(G6_E_UNKNOWN_NATIVE, f"0x{native_hash:016X}", "no mock implementation")
        ret = [0, 0, 0, 0]
        objs = None
        if string_slots or text_slots:  # the layouts the runtime builds (script_objects.h), freed after the call
            objs = ScriptObjects(ctypes.addressof(MOCK_STRING_TYPE_RECORD), ctypes.addressof(MOCK_STRING_ELEM_RECORD))
            slots = objs.convert(slots, string_slots, text_slots)
        h(self, slots, ret)
        del objs
        return ret

    def build_info(self) -> BuildInfo:
        return BuildInfo("1.0.2.1", "mock", "0" * 64, len(self.handlers), 0)

    def now_ms(self) -> int:
        return self.clock_ms

    def log(self, level: str, plugin: str, message: str) -> None:
        self.logs.append((level, plugin, message))
        if not self.quiet:
            super().log(level, plugin, message)

    # -- test controls ---------------------------------------------------------
    def register(self, native_hash: int, handler: Handler) -> None:
        self.handlers[native_hash] = handler

    def step(self, elapsed_ms: int) -> None:
        self.draw.frame_begin()  # as g6_mock_step: a new draw frame (transcript cleared, budget reset)
        self.input.end_tick()  # after the tick's scripts: page claims and injection, claim disables
        self.vehicle.step(self.clock_ms, elapsed_ms)  # the mock car's physics after the tick's scripts
        mock_race.step(self, elapsed_ms)  # AI cars on their drive tasks (mock_race.py)
        self.clock_ms += elapsed_ms
        self.input.scripted.after_step(self.clock_ms)
        w = self.world
        w.controls_just_pressed.clear()
        w.controls_just_released.clear()
        for key, until in list(w.controls_held.items()):
            if until <= self.clock_ms:
                del w.controls_held[key]
                w.controls_just_released.add(key)

    def press_control(self, pad: int, action: int, hold_ms: int = 0) -> None:
        """Press now; the action stays pressed for ``hold_ms`` (at least this tick) and is just released on the
        first tick at or after that."""
        key = (slot_int(pad), slot_int(action))  # as the handler reads them
        self.world.controls_just_pressed.add(key)
        self.world.controls_held[key] = self.clock_ms + max(0, int(hold_ms))

    def press_input(self, token: str, hold_ms: int = 0) -> None:
        """A host pad button, trigger (fully in) or key (``PAD_RB``, ``KEY_2``), held like ``press_control``."""
        self.input.scripted.press(token, max(0, int(hold_ms)), self.clock_ms)

    def set_axis(self, token: str, start: float, end: float, ramp_ms: int = 0) -> None:
        """Ramp a trigger or half stick axis from ``start`` to ``end`` over ``ramp_ms`` (0: set now)."""
        self.input.scripted.set_axis(token, start, end, ramp_ms, self.clock_ms)

    def input_event(self, kind: str, on: bool) -> None:
        """kind: "focus" (the game window has the foreground), "input_menu" (the overlay menu has the input),
        "larp_page" (the simulated LarpCity page is mapped)."""
        sc = self.input.scripted
        if kind == "larp_page":
            self.input.set_page(on)
        elif kind == "focus":
            sc.gate = (sc.gate & ~0x1) if on else (sc.gate | 0x1)
        else:
            sc.gate = (sc.gate | 0x2) if on else (sc.gate & ~0x2)

    def input_config(self, ini_path: str | None) -> None:
        self.input.configure(ini_path)

    def page_version(self, ext_version: int) -> None:
        """The simulated page's extension version (2: host keymap and taps, input ABI 1.2)."""
        self.input.set_page_version(ext_version)

    def page_tap(self, vk: int) -> None:
        """LarpCity's poll saw `vk` go down (extension 2 keys_pressed)."""
        self.input.page_tap(vk)
    # -- phone scenario (sdk/docs/ui_apps.md, "Offline"; the rules of runtime/src/mock_world.cpp) ------------------
    def phone_event(self, value) -> None:
        """"open": the phone app active on its own id; "close": inactive; a hash: active on that state."""
        from ..ui_apps import APP_CELLPHONE
        if value == "close":
            self.ui_apps.set_app(APP_CELLPHONE, False)
        elif value == "open":
            self.ui_apps.set_app(APP_CELLPHONE, True, True, 0)
        else:
            self.ui_apps.set_app(APP_CELLPHONE, True, True, int(value))

    # -- vehicle scenario (sdk/docs/vehicle.md, "Mock car"; the rules of runtime/src/mock_world.cpp) ---------------
    def seat_player(self, veh: MockEntity, seat: int) -> None:
        """The player's seat as the vehicle state reports it: -1 = driver (pilot of an aircraft), else passenger."""
        s = (2 if veh.aircraft else 1) if seat == -1 else 3
        self.vehicle.seat_event(s, veh.handle, veh.aircraft)

    def vehicle_event(self, seat: str) -> None:
        """``driver`` / ``passenger`` / ``pilot`` (a helicopter) / ``exit``: the player takes that seat in the
        scenario's car (made at the player the first time) or helicopter, or gets out."""
        p = self.player
        if seat == "exit":
            p.vehicle = 0
            self.vehicle.seat_event(0, 0, False)
            return
        heli = seat == "pilot"
        h = self.scenario_heli if heli else self.scenario_car
        if not h or h not in self.world.entities:
            h = self.world.spawn("vehicle", model_key("buzzard" if heli else "adder"), p.pos, p.heading)
            self.world.entities[h].aircraft = heli
            if heli:
                self.scenario_heli = h
            else:
                self.scenario_car = h
        v = self.world.entities[h]
        p.vehicle = v.handle
        p.pos = v.pos
        self.seat_player(v, 0 if seat == "passenger" else -1)

    def pause_event(self, on: bool) -> None:
        self.vehicle.pause(on)

    def set_pedal(self, value: float) -> None:
        self.vehicle.pedal(value)

    def damage_player(self, amount: int) -> None:
        """Scenario event: hurt the player ped and the vehicle it is in, unless invincible."""
        ped = self.world.entities[self.player_ped]
        for e in (ped, self.world.entities.get(ped.vehicle)):
            if e is not None and not e.invincible:
                e.health = max(0, e.health - int(amount))

    def set_wanted(self, level: int) -> None:
        """Scenario event: a crime. Sets the wanted level without applying the max."""
        self.world.wanted_level = int(level)

    def set_waypoint(self, pos: Vector3 | None) -> None:
        self.world.waypoint = pos

    @property
    def player(self) -> MockEntity:
        return self.world.entities[self.player_ped]

    # -- default fake natives ---------------------------------------------------
    def _install_defaults(self) -> None:
        w = self.world

        # GTA VI ABI: entity args/returns are 16-byte handles (2 slots); Vector3 params ('w') and
        # returns are one packed 16-byte vector in 2 slots; Vector3* out-params are 16-byte aligned
        # Vec3V buffers (findings/phase5/23_handle_abi.md, correction 2026-11-25).
        def ent(slots, i=0):
            return w.entities.get(slots_entity(slots[i], slots[i + 1]))

        def put_vec(ret, v: Vector3):
            ret[0], ret[1] = vec3_packed_slots(v)

        def b_(slot: int) -> bool:
            return bool(slot & 0xFF)

        # -- seed natives (GTA V semantics; hashes from the seed table) -------
        def player_ped_id(b, s, r): r[0] = b.player_ped
        def player_id(b, s, r): r[0] = 0
        def game_timer(b, s, r): r[0] = b.clock_ms & 0xFFFFFFFF
        def get_hash_key(b, s, r): r[0] = joaat(slot_str(s[0]) or "")
        def does_exist(b, s, r): r[0] = 1 if ent(s) else 0

        def get_coords(b, s, r):
            e = ent(s)
            put_vec(r, e.pos if e else Vector3())

        def set_coords(b, s, r):
            e = ent(s)
            if not e:
                return
            e.pos = slots_vec3(s, 2)  # 'ewbbbbf': entity 0-1, packed pos 2-3, four BOOLs 4-7, float 8
            if e.kind == "vehicle":  # peds in the vehicle move with it
                for p in w.entities.values():
                    if p.vehicle == e.handle:
                        p.pos = e.pos

        def get_heading(b, s, r):
            e = ent(s)
            r[0] = float_slot(e.heading if e else 0.0)

        def get_health(b, s, r):
            e = ent(s)
            r[0] = e.health if e else 0

        # Models are keyed by the whole slot: a 64-bit model key from the observed natives ('m', G-131), or the 32-bit
        # value the GTA V seed natives ('u') pass.
        def request_model(b, s, r):
            w.loaded_models.setdefault(s[0] & MASK64, b.clock_ms + b.model_load_ms)

        def has_model_loaded(b, s, r):
            t = w.loaded_models.get(s[0] & MASK64)
            r[0] = 1 if t is not None and b.clock_ms >= t else 0

        def release_model(b, s, r):
            pass

        def loaded_model_for_seed(slot: int):
            """CREATE_VEHICLE is the GTA V seed hash with a 32-bit Hash slot (no 1.0.2.1 handler). Mock rule: it takes a
            model requested with exactly that value, else one requested with a 64-bit key whose low 32 bits are it."""
            m = slot & 0xFFFFFFFF
            if m in w.loaded_models:
                return m
            return next((k for k in w.loaded_models if k >> 32 and k & 0xFFFFFFFF == m), m)

        def create_vehicle(b, s, r):
            m = loaded_model_for_seed(s[0])
            t = w.loaded_models.get(m)
            if t is None or b.clock_ms < t:
                r[0] = 0  # game returns 0 when the model is not loaded
                return
            pos = Vector3(slot_float(s[1]), slot_float(s[2]), slot_float(s[3]))
            r[0] = w.spawn("vehicle", m, pos, slot_float(s[4]))
            w.entities[r[0]].script_owned = True

        def control_just_pressed(b, s, r):
            r[0] = 1 if (slot_int(s[0]), slot_int(s[1])) in w.controls_just_pressed else 0

        def control_pressed(b, s, r):
            r[0] = 1 if (slot_int(s[0]), slot_int(s[1])) in w.controls_held else 0

        def control_just_released(b, s, r):
            r[0] = 1 if (slot_int(s[0]), slot_int(s[1])) in w.controls_just_released else 0

        def control_released(b, s, r):
            r[0] = 0 if (slot_int(s[0]), slot_int(s[1])) in w.controls_held else 1

        def wait(b, s, r):
            pass  # scripts use the scheduler's wait(); the native is a no-op here

        # -- natives used by the script layer (observed GTA VI hashes) --------
        def set_flag(attr: str):
            def fn(b, s, r):
                e = ent(s)
                if e:
                    setattr(e, attr, b_(s[2]))
            return fn

        def set_heading(b, s, r):
            e = ent(s)
            if e:
                e.heading = slot_float(s[2])

        def get_max_health(b, s, r):
            e = ent(s)
            r[0] = e.max_health if e else 0

        def set_health(b, s, r):
            e = ent(s)
            if e:
                e.health = min(max(slot_int(s[2]), 0), e.max_health)

        def is_visible(b, s, r):
            e = ent(s)
            r[0] = 1 if e and e.visible else 0

        def set_velocity(b, s, r):
            e = ent(s)
            if e:
                e.velocity = slots_vec3(s, 2)

        def get_speed(b, s, r):
            e = ent(s)
            r[0] = float_slot(e.velocity.length() if e else 0.0)

        def get_forward(b, s, r):
            e = ent(s)
            put_vec(r, e.forward() if e else Vector3())

        def get_model(b, s, r):
            e = ent(s)
            r[0] = e.model if e else 0

        def is_dead(b, s, r):
            e = ent(s)
            r[0] = 1 if e and e.health <= 0 else 0

        def get_offset_world(b, s, r):
            e = ent(s)
            if not e:
                put_vec(r, Vector3())
                return
            o = slots_vec3(s, 2)
            put_vec(r, e.pos + e.right() * o.x + e.forward() * o.y + Vector3(0.0, 0.0, o.z))

        def is_in_any_vehicle(b, s, r):
            e = ent(s)
            r[0] = 1 if e and e.vehicle in w.entities else 0

        def get_vehicle_using(b, s, r):
            e = ent(s)
            r[0] = e.vehicle if e and e.vehicle in w.entities else 0

        def set_into_vehicle(b, s, r):  # (e ped, e vehicle, int seat): -1 driver, else passenger
            p, v = ent(s, 0), ent(s, 2)
            if p and v:
                p.vehicle = v.handle
                p.pos = v.pos
                if p.handle == b.player_ped:
                    b.seat_player(v, slot_int(s[4]))

        # In/out Entity* ('X'): the game reads the 16-byte handle at the pointer and writes 16 zero bytes back
        # (findings/phase5/30_script_layer_evidence.md, G-084). DELETE_*: removes a script-created entity;
        # the handle is cleared in every path the mock models. *_AS_NO_LONGER_NEEDED: clears it only when the
        # entity exists and was script-created (the entity stays in the world).
        def delete_entity(b, s, r):
            e = w.entities.get(read_entity_ptr(s[0]))
            if e is not None and e.script_owned:
                was = b.player.vehicle
                w.remove(e.handle)
                if was and not b.player.vehicle:
                    b.vehicle.seat_event(0, 0, False)
            write_entity_ptr(s[0], 0)

        # SET_CONTROL_SHAKE ('iii>n', observed): logged (game.vibrate uses it)
        def control_shake(b, s, r):
            b.log("INFO", "mock", f"control shake {slot_int(s[0])} {slot_int(s[1])} ms frequency {slot_int(s[2])}")

        def no_longer_needed(b, s, r):
            e = w.entities.get(read_entity_ptr(s[0]))
            if e is not None and e.script_owned:
                e.script_owned = False
                write_entity_ptr(s[0], 0)

        def set_fixed(b, s, r):
            e = ent(s)
            if e:
                e.health = e.max_health

        def is_model_valid(b, s, r):
            r[0] = 1 if s[0] & MASK64 else 0

        def cell(x: float, y: float) -> tuple[int, int]:
            # half away from zero, like std::lround in the Luau runner (Python's round() is half-even)
            def r(v: float) -> int:
                return int(math.copysign(math.floor(abs(v) + 0.5), v))
            return r(x), r(y)

        def request_collision(b, s, r):
            p = slots_vec3(s, 0)
            w.collision_cells.setdefault(cell(p.x, p.y), b.clock_ms + COLLISION_LOAD_MS)

        def waypoint_active(b, s, r):
            r[0] = 1 if w.waypoint is not None else 0

        def waypoint_coords(b, s, r):
            put_vec(r, w.waypoint or Vector3())

        def ground_z(b, s, r):  # 'wFV>b': packed coord 0-1, float* 2, Vector3* 3
            p = slots_vec3(s, 0)
            t = w.collision_cells.get(cell(p.x, p.y))
            found = t is not None and b.clock_ms >= t and p.z > GROUND_Z
            write_int_out(s[2], float_slot(GROUND_Z if found else 0.0))
            write_vec3_out(s[3], Vector3(0.0, 0.0, 1.0) if found else Vector3())
            r[0] = 1 if found else 0

        def set_time_scale(b, s, r):
            w.time_scale = slot_float(s[0])

        def clock_part(div: int, mod: int):
            def fn(b, s, r):
                r[0] = (w.clock_seconds // div) % mod
            return fn

        def set_clock_time(b, s, r):
            w.clock_seconds = (slot_int(s[0]) * 3600 + slot_int(s[1]) * 60 + slot_int(s[2])) % 86400

        def add_clock_time(b, s, r):
            delta = slot_int(s[0]) * 3600 + slot_int(s[1]) * 60 + slot_int(s[2])
            w.clock_seconds = (w.clock_seconds + delta) % 86400

        def pause_clock(b, s, r):
            w.clock_paused = b_(s[0])

        def noop(b, s, r):
            pass

        # GET/CLEAR_PLAYER_WANTED_LEVEL take a ped ('e', 2 slots): the game resolves it with the ped resolver and
        # a null or non-player ped reads 0 / clears nothing (re-db script-vm.param_types.json, G-090).
        def is_player_ped(b, s):
            return slots_entity(s[0], s[1]) == b.player_ped

        def wanted_level(b, s, r):
            r[0] = w.wanted_level if is_player_ped(b, s) else 0

        def clear_wanted(b, s, r):
            if is_player_ped(b, s):
                w.wanted_level = 0

        def max_wanted(b, s, r):
            r[0] = w.max_wanted_level

        # Scenario points ('h', 16-byte non-entity handles, G-099): a non-zero registry id gives lo = 0x5C<<56 | id,
        # hi = 0x5C5C; id 0 gives 16 zero bytes. DOES_SCENARIO_POINT_EXIST needs both halves (round-trip check).
        def registered_scenario_point(b, s, r):
            i = s[0] & 0xFFFFFFFF
            r[0], r[1] = ((MOCK_SCENARIO_LO | i), MOCK_SCENARIO_HI) if i else (0, 0)

        def scenario_point_exists(b, s, r):
            r[0] = 1 if s[0] & 0xFFFFFFFF and s[0] >> 32 == MOCK_SCENARIO_LO >> 32 and s[1] == MOCK_SCENARIO_HI else 0

        # _UILOG cached objective ('T>n', 'q>n', '>n'): the text object is read the game's way (read_script_text);
        # SET keeps at most 511 bytes (the game copies 0x200 bytes with the NUL to +0x130); PRINT shows the text
        # only when it is not empty and records (now, text, ms); CLEAR empties it.
        # PRINT sets the display flag and time (a negative time: no timeout, a mock assumption); the time runs
        # out after that many game ms. SET while the objective is displayed re-shows it with 7500 ms (findings
        # 35 §5). _UILOG_IS_CACHED_OBJECTIVE_DISPLAYED: flag set, time left and text not empty (findings 38 §3.1).
        def objective_set(b, s, r):
            text = read_script_text(s[0]) or ""
            shown = w.objective_displayed(b.clock_ms)
            w.objective_text = text.encode("utf-8")[:511].decode("utf-8", "ignore")
            if shown:
                w.objective_until = b.clock_ms + OBJECTIVE_RESHOW_MS

        def objective_print(b, s, r):
            if w.objective_text:
                ms = slot_int(s[0])
                w.objective_flag = True
                w.objective_until = b.clock_ms + ms if ms >= 0 else None
                w.objectives_shown.append((b.clock_ms, w.objective_text, ms))
                b.log("INFO", "mock", f"objective shown: {w.objective_text} ({ms} ms)")

        def objective_displayed(b, s, r):
            r[0] = 1 if w.objective_displayed(b.clock_ms) else 0

        def busyspinner_text(b, s, r):  # _BUSYSPINNER_SET_TEXT ('S>n'): the String read the game's way
            raw = (read_script_string(s[0]) or "").encode("utf-8")[:127]
            w.busy_spinner_on = True
            w.busy_spinner_text = raw.decode("utf-8", "ignore")
            b.log("INFO", "mock", f"busyspinner: {w.busy_spinner_text}")

        def objective_clear(b, s, r):
            if w.objective_text:
                b.log("INFO", "mock", "objective cleared")
            w.objective_text = ""
            w.objective_flag = False

        # Busy spinner (findings 43 §1): SET turns slot 8 on now and copies at most 127 bytes, dropping a UTF-8
        # sequence cut at the end (0x144dac8f0 + 0x1454f9210); OFF clears it; IS_ON reads it.
        def busyspinner_off(b, s, r):
            if w.busy_spinner_on:
                b.log("INFO", "mock", "busyspinner off")
            w.busy_spinner_on = False

        def busyspinner_is_on(b, s, r):
            r[0] = 1 if w.busy_spinner_on else 0

        # DATABINDING under ScriptDatastoreRoot (findings 37 §G-121, 43 §3): path 0 (None) is the default parent,
        # every other path object is refused here (the mock has no script uint[] arrays). Adds return 0 while the
        # store is closed or the parent is not a container.
        def ds_add(b, parent: int, key: int, kind: str, value) -> int:
            key &= 0xFFFFFFFF
            if not w.datastore_open:
                return 0
            if parent and (parent not in w.datastore or w.datastore[parent][2] != "container"):
                b.log("WARN", "mock", f"datastore: add under {parent} refused (not a container)")
                return 0
            for i, e in w.datastore.items():
                if e[0] == parent and e[1] == key:
                    return i  # mock assumption: an existing key returns its id
            i = w.datastore_next_id
            w.datastore_next_id += 1
            w.datastore[i] = [parent, key, kind, value]
            b.log("INFO", "mock", f"datastore: add {kind} 0x{key:08X} under {parent or 'root'} = id {i}"
                  + ("" if kind == "container" else f" ({ds_fmt(kind, value)})"))
            return i

        def ds_fmt(kind: str, value) -> str:
            return f"{value:g}" if kind == "float" else ("true" if value else "false") if kind == "bool" else str(value)

        def ds_add_from_path(b, s, r):
            if s[0]:
                b.log("WARN", "mock", "datastore: a path object is not modelled; use path 0")
                r[0] = 0
                return
            r[0] = ds_add(b, 0, s[1], "container", None)

        def ds_add_container(b, s, r):
            r[0] = ds_add(b, s[0] & 0xFFFFFFFF, s[1], "container", None)

        def ds_add_int(b, s, r):
            r[0] = ds_add(b, s[0] & 0xFFFFFFFF, s[1], "int", slot_int(s[2]))

        def ds_add_float(b, s, r):
            r[0] = ds_add(b, s[0] & 0xFFFFFFFF, s[1], "float", slot_float(s[2]))

        def ds_add_bool(b, s, r):
            r[0] = ds_add(b, s[0] & 0xFFFFFFFF, s[1], "bool", bool(s[2] & 0xFF))

        def ds_write(kind: str, conv):
            def h(b, s, r):
                i = s[0] & 0xFFFFFFFF
                e = w.datastore.get(i)
                if e is None or e[2] != kind:
                    b.log("WARN", "mock", f"datastore: write {kind} to id {i} ignored (no such {kind} entry)")
                    return
                e[3] = conv(s[1])
                b.log("INFO", "mock", f"datastore: id {i} = {ds_fmt(kind, e[3])}")
            return h

        def ds_read(kind: str):
            def h(b, s, r):
                e = w.datastore.get(s[0] & 0xFFFFFFFF)
                r[0] = (int(e[3]) & 0xFFFFFFFF) if e is not None and e[2] == kind else 0
            return h

        def ds_remove(b, s, r):
            i = s[0] & 0xFFFFFFFF
            if i not in w.datastore:
                return
            gone = {i}
            changed = True
            while changed:
                changed = False
                for j, e in w.datastore.items():
                    if j not in gone and e[0] in gone:
                        gone.add(j)
                        changed = True
            for j in gone:
                del w.datastore[j]
            b.log("INFO", "mock", f"datastore: removed id {i} ({len(gone)} entries)")

        # Script entity registry (_GET_REGISTERED_*, 'u>e' / 'u>i' / 'u>h'): MOCK_REGISTRY ids only, and only for a
        # lookup of the id's type (the game's typed builder returns a null handle otherwise). The ped lookup also
        # takes a perschar id and returns its ped, as the game's does.
        def registered(*tags):
            def fn(b, s, r):
                i = s[0] & 0xFFFFFFFF
                rec = MOCK_REGISTRY.get(i)
                r[0], r[1] = (w.registered_entity(i), 0) if rec and rec[0] in tags else (0, 0)
            return fn

        def registered_perschar(b, s, r):
            i = s[0] & 0xFFFFFFFF
            rec = MOCK_REGISTRY.get(i)
            r[0], r[1] = (MOCK_PERSCHAR_LO | i, MOCK_PERSCHAR_HI) if rec and rec[0] == "perschar" else (0, 0)

        def registered_volume(b, s, r):
            rec = MOCK_REGISTRY.get(s[0] & 0xFFFFFFFF)
            r[0] = rec[1] if rec and rec[0] == "volume" else 0xFFFFFFFF  # -1: no volume

        # 2D draw builder (_DRAW_RECT 'ifffffiiii>n', _DRAW_SPRITE_WITH_UV 'qqfffffiiiiffff>n'): colours clamped to
        # 0..255 as the builder does; one "draw rect ..." / "draw sprite ..." log line whenever the item differs
        # from the last one of its kind logged (a mod draws every tick).
        def chan(slot: int) -> int:
            return min(max(slot_int(slot), 0), 255)

        def draw_line(b, kind: str, line: str) -> None:
            if w.draw_last.get(kind) != line:
                w.draw_last[kind] = line
                b.log("INFO", "mock", line)

        def draw_rect(b, s, r):
            x, y, wd, ht, hd = (slot_float(v) for v in s[1:6])
            draw_line(b, "rect", f"draw rect {x:.3f} {y:.3f} {wd:.3f} {ht:.3f} heading {hd:.1f} "
                                 f"rgba {chan(s[6])} {chan(s[7])} {chan(s[8])} {chan(s[9])} p0 {slot_int(s[0])}")

        def draw_sprite(b, s, r):
            x, y, wd, ht, hd = (slot_float(v) for v in s[2:7])
            u1, v1, u2, v2 = (slot_float(v) for v in s[11:15])
            draw_line(b, "sprite", f"draw sprite 0x{s[0]:x} 0x{s[1]:x} {x:.3f} {y:.3f} {wd:.3f} {ht:.3f} "
                                   f"heading {hd:.1f} rgba {chan(s[7])} {chan(s[8])} {chan(s[9])} {chan(s[10])} "
                                   f"uv {u1:.3f} {v1:.3f} {u2:.3f} {v2:.3f}")

        # SET_PLAYER_WANTED_LEVEL ('ei>n'): the player ped only (G-090 resolver); level <= 0 clears; the max is
        # not applied (not established for the game).
        def set_wanted_level(b, s, r):
            if is_player_ped(b, s):
                w.wanted_level = max(slot_int(s[2]), 0)

        # _SET_PED_BLACKBOARD_HASH ('euui>n'): stored per (ped, variable) for an existing ped, and logged.
        def blackboard_hash(b, s, r):
            e = ent(s)
            if e and e.kind == "ped":
                var, val, timer = s[2] & 0xFFFFFFFF, s[3] & 0xFFFFFFFF, slot_int(s[4])
                w.blackboard[(e.handle, var)] = (val, timer)
                b.log("INFO", "mock", f"blackboard hash on 0x{e.handle:x}: 0x{var:08x} = 0x{val:08x} "
                                      f"(remove timer {timer})")

        # DECOR_REGISTER ('ui>n') records the type; DECOR_SET_STRING ('euu>b') stores the value and returns true
        # only for an existing entity and a decorator registered with type 4 (the handler's type check, findings
        # 38 §2.2; that the registered type is the checked field is a mock assumption).
        def decor_register(b, s, r):
            w.decor_types[s[0] & 0xFFFFFFFF] = slot_int(s[1])

        def decor_set_string(b, s, r):
            e = ent(s)
            name, val = s[2] & 0xFFFFFFFF, s[3] & 0xFFFFFFFF
            if e and w.decor_types.get(name) == 4:
                w.decors[(e.handle, name)] = val
                b.log("INFO", "mock", f"decor string on 0x{e.handle:x}: 0x{name:08x} = 0x{val:08x}")
                r[0] = 1
            else:
                r[0] = 0

        # TASK_REACT ('eewuffi>n'): logged for an existing ped.
        def task_react(b, s, r):
            e = ent(s)
            if e and e.kind == "ped":
                p = slots_vec3(s, 4)
                b.log("INFO", "mock", f"task react 0x{e.handle:x}: to 0x{s[2]:x} at {p.x:.1f} {p.y:.1f} {p.z:.1f} "
                                      f"reaction 0x{s[6] & 0xFFFFFFFF:08x} p6 {slot_float(s[7]):.2f} "
                                      f"p7 {slot_float(s[8]):.2f} p8 {slot_int(s[9])}")

        # ADD_RELATIONSHIP_GROUP ('uI>b'): name 0 -> false; otherwise the group hash written back is the name
        # (a mock assumption) and the result is true. REMOVE_RELATIONSHIP_GROUP ('u>n') drops it. Both log.
        def add_relationship_group(b, s, r):
            name = s[0] & 0xFFFFFFFF
            if not name:
                r[0] = 0
                return
            w.relationship_groups.add(name)
            write_int_out(s[1], name)
            b.log("INFO", "mock", f"relationship group added 0x{name:08x}")
            r[0] = 1

        def remove_relationship_group(b, s, r):
            name = s[0] & 0xFFFFFFFF
            if name in w.relationship_groups:
                w.relationship_groups.discard(name)
                b.log("INFO", "mock", f"relationship group removed 0x{name:08x}")

        def set_max_wanted(b, s, r):
            w.max_wanted_level = slot_int(s[0])
            w.wanted_level = min(w.wanted_level, max(w.max_wanted_level, 0))

        for h, fn in {
            # seed hashes
            0x4EDE34FBADD967A6: wait,
            0xD24D37CC275948CC: get_hash_key,
            0x9CD27B0045628463: game_timer,
            0xD80958FC74E988A6: player_ped_id,
            0x4F8644AF03D0E0D6: player_id,
            0x47E385B0D957C8D4: player_id,  # GET_PLAYER_INDEX (observed; the handler returns 0)
            0x7239B21A38F536BA: does_exist,
            0x3FEF770D40960D5A: get_coords,
            0x06843DA7060A026B: set_coords,  # also the observed GTA VI hash
            0xE83D4F9BA2A38914: get_heading,
            0xEEF059FAD016D209: get_health,
            0x963D27A58DF860AC: request_model,
            0x98A4EB5D89A0C952: has_model_loaded,
            0xE532F5D78798DAAB: release_model,
            0xAF35D0D2583051B0: create_vehicle,
            0x580417101DDB492F: control_just_pressed,  # also the observed GTA VI hash
            # observed GTA VI hashes (sdk/docs/script_layer.md, "Mock world")
            0x096275889B8E0EE0: player_ped_id,
            0xD42BD6EB2E0F1677: does_exist,
            0xA86D5F069399F44D: get_coords,
            0xC230DD956E2F5507: get_heading,
            0xCF2B9C0645C4651B: set_heading,
            0x82368787EA73C0F7: get_health,
            0x15D757606D170C3C: get_max_health,
            0xAC2767ED8BDFAB15: set_health,
            0xA5C38736C426FCB8: set_flag("invincible"),
            0x7D9EFB7AD6B19754: set_flag("frozen"),
            0x1794B4FCC84D812F: set_flag("visible"),
            0xFFC96ECB7FA404CA: is_visible,
            0x1C99BB7B6E96D16F: set_velocity,
            0xFB6BA510A533DF81: get_speed,
            0x2412D9C05BB09B97: get_forward,
            0xDA76A9F39210D365: get_model,
            0x7D5B1F88E7504BBA: is_dead,
            0x1899F328B0E12848: get_offset_world,
            0xB128377056A54E2A: set_flag("can_ragdoll"),
            0x997ABD671D25CA0B: is_in_any_vehicle,
            0x6094AD011A2EA87D: get_vehicle_using,
            0xF75B0D629E1C063D: set_into_vehicle,
            0x79811282A9D1AE56: set_fixed,
            0xFA28FE3A6246FC30: request_model,
            0x1283B8B89DD5D1B6: has_model_loaded,
            0x4AD96EF928BD4F9A: release_model,
            0x392C8D8E07B70EFC: is_model_valid,
            0x0A3720F162A033C9: request_collision,
            0x202B1BBFC6AB5EE4: waypoint_active,
            0x29B30D07C3F7873B: waypoint_coords,
            0x2A29CA9A6319E6AB: ground_z,
            0x9682AF6050854856: set_time_scale,
            0x4F67E8ECA7D3F667: game_timer,
            0xC82CF208C2B19199: clock_part(3600, 24),
            0x4E162231B823DBBF: clock_part(60, 60),
            0xB6101ABE62B5F080: clock_part(1, 60),
            0x3A52C59FFB2DEED8: set_clock_time,
            0xAB7C251C7701D336: add_clock_time,
            0x4D1A590C92BF377E: pause_clock,
            0xF3A21BCD95725A4A: control_pressed,
            0x50F940259D3841E6: control_just_released,
            0x648EE3E7F38877DD: control_released,
            0xFE99B66D079CF6BC: noop,
            0xABC532F9098BFD9D: wanted_level,
            0x4E4B996C928C7AA6: clear_wanted,
            0xD04CFAD1E2B7984A: max_wanted,
            0xE3A0EFAFF3DFE27B: registered_scenario_point,  # _GET_REGISTERED_SCENARIO_POINT ('u>h')
            0x841475AC96E794D1: scenario_point_exists,      # DOES_SCENARIO_POINT_EXIST ('h>b')
            0x28A4BD2CEE236E19: set_max_wanted,
            0x4CD38C78BD19A497: delete_entity,      # DELETE_ENTITY
            0xCC0EF140F99365C5: delete_entity,      # DELETE_PED
            0xE20A909D8C4A70F8: delete_entity,      # DELETE_VEHICLE
            0x931914268722C263: delete_entity,      # DELETE_OBJECT
            0x4971D2F8162B9674: no_longer_needed,   # SET_ENTITY_AS_NO_LONGER_NEEDED
            0x2595DD4236549CE3: no_longer_needed,   # SET_PED_AS_NO_LONGER_NEEDED
            0x629BFA74418D6239: no_longer_needed,   # SET_VEHICLE_AS_NO_LONGER_NEEDED
            0x3AE22DEB5BA5A3E6: no_longer_needed,   # SET_OBJECT_AS_NO_LONGER_NEEDED
            0x0CB5D1E14473D8A5: objective_set,      # _UILOG_SET_CACHED_OBJECTIVE ('T>n')
            0xE9990552DEC71600: objective_print,    # _UILOG_PRINT_CACHED_OBJECTIVE ('q>n')
            0xDFF0D417277B41F8: objective_clear,    # _UILOG_CLEAR_CACHED_OBJECTIVE ('>n')
            0x7F78CD75CC4539E4: busyspinner_text,   # _BUSYSPINNER_SET_TEXT ('S>n')
            0x58F441B90EA84D06: busyspinner_off,    # BUSYSPINNER_OFF ('>n')
            0x823BF7B1DF613A21: busyspinner_is_on,  # BUSYSPINNER_IS_ON ('>b')
            0xD7DB94AB78E8EBE4: ds_add_from_path,   # _DATABINDING_ADD_DATA_CONTAINER_FROM_PATH_BY_HASH ('su>i')
            0x98BB14345BB68257: ds_add_container,   # _DATABINDING_ADD_DATA_CONTAINER_BY_HASH ('iu>i')
            0x267F9527F4350ADE: ds_add_int,         # _DATABINDING_ADD_DATA_INT_BY_HASH ('iui>i')
            0xEEE019373C7A9589: ds_add_float,       # _DATABINDING_ADD_DATA_FLOAT_BY_HASH ('iuf>i')
            0xBC95D3AE2ECA70D6: ds_add_bool,        # _DATABINDING_ADD_DATA_BOOL_BY_HASH ('iub>i')
            0x335C3F6B3766B8D9: ds_write("int", slot_int),               # _DATABINDING_WRITE_DATA_INT ('ii>n')
            0xDF504BECEB15DA93: ds_write("float", slot_float),           # _DATABINDING_WRITE_DATA_FLOAT ('if>n')
            0xAB888B4B91046770: ds_write("bool", lambda v: bool(v & 0xFF)),  # _DATABINDING_WRITE_DATA_BOOL ('ib>n')
            0x570784D782597512: ds_read("int"),     # DATABINDING_READ_INT ('i>i')
            0x5EEFBD4B6D7CD6EB: ds_read("bool"),    # _DATABINDING_READ_DATA_BOOL ('i>i')
            0x0AE9938D0541F2DA: ds_remove,          # _DATABINDING_REMOVE_DATA_ENTRY ('u>n')
            0xB6969AE552C6E537: objective_displayed,  # _UILOG_IS_CACHED_OBJECTIVE_DISPLAYED ('>b')
            0x4CF27CB4CA538E0D: registered("ped", "perschar"),  # _GET_REGISTERED_PED
            0x756CD37D14B03371: registered("vehicle"),           # _GET_REGISTERED_VEHICLE
            0x58B552E6A5652281: registered("train"),             # _GET_REGISTERED_TRAIN
            0x1660AC5AAF47CE2E: registered("prop"),              # _GET_REGISTERED_PROP
            0x29454F052443C9EB: registered("pickup"),            # _GET_REGISTERED_PICKUP
            0xD4DC75D4B87334BA: registered("weaponpickup"),      # _GET_REGISTERED_WEAPON_PICKUP
            0x5E355622C5AF21D1: registered("perschar"),          # _GET_REGISTERED_PERSCHAR_PED
            0xBD3BAFF6D642EFC4: registered_perschar,             # _GET_REGISTERED_PERSCHAR
            0xD9711FCEA997E8F7: registered_volume,               # _GET_REGISTERED_VOLUME
            0x2A73138A3AA3F3CC: draw_rect,                       # _DRAW_RECT
            0x5D318F9A72B2464F: draw_sprite,                     # _DRAW_SPRITE_WITH_UV
            0x48B3886C1358D0D5: control_shake,                   # SET_CONTROL_SHAKE
            0xC827D3A0773681A1: set_wanted_level,                # SET_PLAYER_WANTED_LEVEL
            0xA762C9D6CF165E0D: blackboard_hash,                 # _SET_PED_BLACKBOARD_HASH
            0x0B253D644E3C36B3: decor_register,                  # DECOR_REGISTER
            0x0671C1A3FF7AFDFC: decor_set_string,                # DECOR_SET_STRING
            0xC4C32C31920E1B70: task_react,                      # TASK_REACT
            0x387E306529592436: add_relationship_group,          # ADD_RELATIONSHIP_GROUP
            0xB6BA2444AB393DA2: remove_relationship_group,       # REMOVE_RELATIONSHIP_GROUP
        }.items():
            self.register(h, fn)


def write_vec3_out(address: int, v: Vector3) -> None:
    """Helper for mock handlers that implement Vector3* out-params: one 16-byte Vec3V store. The game
    uses vmovaps here, which faults on a misaligned address, so the mock refuses one too."""
    if address % 16:
        raise ValueError(f"Vector3* out-param at 0x{address:X} is not 16-byte aligned")
    s = Vec3Packed.from_address(address)
    s.x, s.y, s.z, s.w = v.x, v.y, v.z, 0.0


def write_int_out(address: int, value: int) -> None:
    ctypes.c_int64.from_address(address).value = value
