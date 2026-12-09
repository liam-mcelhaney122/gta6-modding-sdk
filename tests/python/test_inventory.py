"""Read-only inventory, money and owned cars (API 0.9, sdk/docs/inventory.md): the pure-Python mock and the C mock
(gta6mod_mock.dll, when built) behind gta6mod.inventory give the same answers; the ctypes mirrors match gta6mod.h
(the sizes tests/c/headers_check.cpp asserts); the balances example's log lines."""
import ctypes
import os
import runpy
import sys
import unittest

SDK = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import inventory, runtime, scenario, script  # noqa: E402
from gta6mod.inventory import (LOCAL_PLAYER, SLOT_CASH, SLOT_STASH, SLOT_UNNAMED_060676CB,  # noqa: E402
                               SLOT_UNNAMED_54A4FBDB, E_NOT_FOUND, E_NOT_IMPLEMENTED, InventoryError, StoreReason,
                               garage, money)

EXAMPLES = os.path.join(SDK, "examples", "python")
MOCK_DLLS = [os.path.join(SDK, "build", "gta6mod_mock.dll"), os.path.join(SDK, "build", "luau", "gta6mod_mock.dll")]
MOCK_DLL = max((p for p in MOCK_DLLS if os.path.exists(p)), key=os.path.getmtime, default=None)


def mock_has_inventory(path) -> bool:
    if not path:
        return False
    try:
        return hasattr(ctypes.CDLL(path), "g6_mock_inventory_reset")
    except OSError:
        return False


class Car:
    """A stand-in Vehicle wrapper (only .handle is used)."""

    def __init__(self, handle):
        self.handle = handle


class Contract:
    """The same checks against either mock. Subclasses set up self.layer (the backend's inventory layer)."""

    PLAYER = 0x100

    def test_status_and_ids(self):
        st = inventory.status()
        self.assertTrue(st.available and st.money_ok and st.garage_ok and st.natives_ok, st)
        self.assertTrue(inventory.available())
        self.assertEqual(inventory.local(), 0xC0000001)
        self.assertEqual(inventory.from_ped(Car(self.PLAYER)), 0xC0000001)
        self.assertIsNone(inventory.from_ped(Car(0x555)))
        self.assertEqual(inventory.from_id(0xC0000002), 0xC0000002)
        self.assertEqual(inventory.from_id(LOCAL_PLAYER), LOCAL_PLAYER)
        self.assertIsNone(inventory.from_id(0xC0000007))

    def test_money(self):
        self.assertEqual(money.get(), 1500)
        self.assertEqual(money.get(slot=SLOT_STASH), 250)
        self.assertEqual(money.get(0xC0000002), 320)
        self.assertEqual(money.get(Car(self.PLAYER)), 1500)
        m = money.read()
        self.assertEqual((m.inventory_id, m.special, m.cash, m.stash, m.unnamed_545aa73a, m.total),
                         (0xC0000001, False, 1500, 250, 10000, 11750))
        self.assertEqual(money.total(), 11750)
        self.layer.mock.set_balance(0xC0000001, SLOT_UNNAMED_060676CB, 5)
        self.layer.mock.set_balance(0xC0000001, SLOT_UNNAMED_54A4FBDB, 77)   # not in the total
        self.assertEqual(money.total(), 11755)
        self.assertEqual(money.get(slot=SLOT_UNNAMED_54A4FBDB), 77)
        self.layer.mock.set_balance(0xD0000001, SLOT_CASH, 40)
        self.layer.mock.set_balance(0xD0000001, SLOT_STASH, 1000)
        s = money.read(0xD0000001)
        self.assertEqual((s.special, s.total), (True, 40))
        self.layer.mock.set_balance(0xC0000001, SLOT_CASH, -(1 << 63))   # signed 64-bit, the game's adds wrap
        self.layer.mock.set_balance(0xC0000001, SLOT_STASH, -1)
        self.assertEqual(money.get(), -(1 << 63))
        self.assertEqual(money.total(), -(1 << 63) + 10004)   # (-1 - 2**63 + 10005) mod 2**64
        with self.assertRaises(InventoryError) as e:
            money.get(0xC0000007)
        self.assertEqual(e.exception.status, E_NOT_FOUND)
        with self.assertRaises(InventoryError):
            money.get(Car(0x555))

    def test_garage(self):
        cars = garage.owned_vehicles()
        self.assertEqual([(c.vehicle_id, c.estate_id, c.car_slot, c.stored) for c in cars],
                         [(101, 0, 0, False), (102, 0x1001, 0x2001, True)])
        self.assertEqual([c.item_id for c in cars], [0x4D4F434C, 0x4D4F434D])   # mock values
        self.assertEqual(cars[0].flags, inventory.OWNED_ITEM_ID | inventory.OWNED_COMPONENT)
        car = Car(0x200)
        self.assertEqual(garage.vehicle_id_of(car), 0)
        self.assertIsNone(garage.record_of(car))
        self.layer.mock.decorate(0x200, 102)
        self.assertEqual(garage.vehicle_id_of(car), 102)
        self.assertEqual(garage.record_of(car).estate_id, 0x1001)
        self.layer.mock.decorate(0x200, 999)   # a decorator with no owned record
        self.assertIsNone(garage.record_of(car))
        ans = garage.can_store(car)
        self.assertTrue(ans and ans.can)
        self.assertEqual(ans.reason, StoreReason.OK)
        self.layer.mock.store_answer(False, StoreReason.TOO_BIG)
        self.assertEqual(garage.can_store(car, 0x1001, 1).reason, StoreReason.TOO_BIG)
        self.layer.mock.store_answer(False, 12)
        self.assertIs(garage.can_store(car).reason, StoreReason.UNNAMED_12)
        with self.assertRaises(InventoryError):
            garage.can_store(car, flag=2)
        with self.assertRaises(InventoryError):
            garage.can_store(Car(0))
        self.layer.mock.clear_cars()
        self.layer.mock.add_car(7, 0x1001, 0x2002)
        self.assertEqual([c.vehicle_id for c in garage.owned_vehicles()], [7])

    def test_unavailable(self):
        self.layer.mock.enable(False)
        self.assertFalse(inventory.available())
        self.assertIn("enable=0", inventory.status().reason)
        with self.assertRaises(InventoryError) as e:
            money.get()
        self.assertEqual(e.exception.status, E_NOT_IMPLEMENTED)
        self.layer.mock.reset()
        self.assertEqual(money.get(), 1500)


class TestPythonMock(Contract, unittest.TestCase):
    def setUp(self):
        self.rt = runtime.use_mock(quiet=True)
        script.reset()
        self.layer = self.rt.backend.inventory
        self.PLAYER = self.rt.backend.player_ped

    def test_ui_frame_refused(self):
        b = self.rt.backend
        b.ui.in_frame = True
        try:
            with self.assertRaises(InventoryError) as e:
                money.get()
            self.assertEqual(e.exception.status, inventory.E_NOT_ON_SCRIPT_THREAD)
        finally:
            b.ui.in_frame = False


@unittest.skipUnless(mock_has_inventory(MOCK_DLL), "gta6mod_mock.dll with the inventory table not built")
class TestCMock(Contract, unittest.TestCase):
    def setUp(self):
        self.rt = runtime.use_cabi(MOCK_DLL)
        script.reset()
        self.layer = self.rt.backend.inventory
        self.assertIsNotNone(self.layer)
        self.assertIsNotNone(self.layer.mock)
        self.layer.mock.reset()

    def tearDown(self):
        self.layer.mock.reset()


class TestMirrors(unittest.TestCase):
    def test_sizes(self):
        P = ctypes.sizeof(ctypes.c_void_p)
        self.assertEqual(ctypes.sizeof(inventory.G6Money), 64)
        self.assertEqual(inventory.G6Money.cash.offset, 16)
        self.assertEqual(inventory.G6Money.total.offset, 56)
        self.assertEqual(ctypes.sizeof(inventory.G6OwnedVehicle), 40)
        self.assertEqual(inventory.G6OwnedVehicle.flags.offset, 36)
        self.assertEqual(ctypes.sizeof(inventory.G6InventoryStatus), 240)
        self.assertEqual(inventory.G6InventoryStatus.reason.offset, 40)
        self.assertEqual(ctypes.sizeof(inventory.G6InventoryApi), 8 + 10 * P)

    def test_total(self):
        self.assertEqual(inventory.total(False, 1, 2, 3, 4, 5), 15)
        self.assertEqual(inventory.total(True, 1, 2, 3, 4, 5), 1)
        self.assertEqual(inventory.total(False, (1 << 63) - 1, 1, 0, 0, 0), -(1 << 63))


BALANCE_LINES = [
    "inventory 0xC0000001: cash 1500, stash 250, 545AA73A 10000, 3CC9BCDC 0, 060676CB 0, total 11750",
    "owned cars: 2",
    "  vehicle id 101, item 0x4D4F434C, not in an estate",
    "  vehicle id 102, item 0x4D4F434D, estate 0x1001, car slot 0x2001",
]


class TestExample(unittest.TestCase):
    def run_example(self, ms, evs, prepare=None):
        rt = runtime.use_mock(quiet=True)
        sched = script.reset()
        if prepare:
            prepare(rt.backend)
        runpy.run_path(os.path.join(EXAMPLES, "balances.py"), run_name="__gta6mod__")
        scenario.drive(sched, rt.backend, ms, evs)
        self.assertEqual([s.name for s in sched.scripts if s.error], [])
        return [msg for _, src, msg in rt.backend.logs if src == "balances"]

    def test_on_foot(self):
        logs = self.run_example(1000, [])
        self.assertEqual(logs, BALANCE_LINES)

    def test_in_an_owned_car(self):
        def prepare(b):
            b.vehicle_event("driver")
            b.inventory.mock.decorate(b.scenario_car, 102)
        logs = self.run_example(1000, [], prepare)
        self.assertEqual(logs[:4], BALANCE_LINES)
        self.assertEqual(logs[4], "this car: owned, vehicle id 102; can store: yes")

    def test_unavailable(self):
        logs = self.run_example(1000, [], lambda b: b.inventory.mock.enable(False))
        self.assertEqual(logs, ["inventory unavailable: disabled: [inventory] enable=0 (mock: enable(False))"])


if __name__ == "__main__":
    unittest.main()
