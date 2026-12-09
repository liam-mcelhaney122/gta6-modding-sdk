"""Read-only money, inventory and owned cars (API 0.9; reference: sdk/docs/inventory.md).

The runtime's ``g6_inventory_api`` (gta6mod.h) asks the game itself: its balance reader, its balance total, its
owned-vehicle iterator and three natives. Nothing here writes; giving or taking money and cars needs the game's
transaction layout, which is not known yet::

    from gta6mod import inventory
    from gta6mod.inventory import money, garage

    cash = money.get()                         # cash on the local player (slot CASH)
    m = money.read()                           # every balance slot and the game's own total
    print(m.cash, m.stash, m.total)
    for car in garage.owned_vehicles():        # the local player's owned cars (item GUID, vehicle id, estate ...)
        print(hex(car.vehicle_id), hex(car.estate_id))
    rec = garage.record_of(player.vehicle())   # the owned record of a car, or None
    ans = garage.can_store(player.vehicle())   # StoreAnswer(can=..., reason=StoreReason....)

Rules (the runtime's, kept by the mocks):

* Call from a script tick (the game script thread), like a native. Elsewhere the runtime answers
  ``NOT_ON_SCRIPT_THREAD`` and these functions raise ``InventoryError``.
* An inventory is named by its 32-bit id (``0xC0000001`` style). ``LOCAL_PLAYER`` (0, the default everywhere) is
  the local player's own inventory as the game's local getters find it.
* Slot names: ``SLOT_CASH`` and ``SLOT_STASH`` are named after the telemetry fields they feed; ``SLOT_UNNAMED_*``
  are hashes whose meaning is unknown. None of this has been checked in the game yet.
* The table can be unavailable (code self-check failed, ``[inventory] enable=0``): ``status().reason`` says why.
"""
from __future__ import annotations

import ctypes
import enum
from dataclasses import dataclass

INVENTORY_ABI_MAJOR = 1

LOCAL_PLAYER = 0
ITEM_CURRENCY_CASH = 0x7C407083

SLOT_CASH = 0x96F2DE61
SLOT_STASH = 0xA1768710
SLOT_UNNAMED_545AA73A = 0x545AA73A
SLOT_UNNAMED_060676CB = 0x060676CB
SLOT_UNNAMED_3CC9BCDC = 0x3CC9BCDC
SLOT_UNNAMED_54A4FBDB = 0x54A4FBDB
SLOT_CURRENCY = 0xCE548CF5

OWNED_ITEM_ID = 0x01
OWNED_COMPONENT = 0x02

# g6_status values used here
OK, E_INVALID_ARG, E_NOT_ON_SCRIPT_THREAD, E_NOT_IMPLEMENTED, E_NOT_FOUND, E_BAD_DATA, E_INTERNAL = 0, 1, 5, 8, 10, 11, 100
_STATUS_TEXT = {E_INVALID_ARG: "invalid argument", E_NOT_ON_SCRIPT_THREAD: "not on the script thread (call from a tick)",
                E_NOT_IMPLEMENTED: "the inventory table is unavailable (see inventory.status().reason)",
                E_NOT_FOUND: "not found", E_BAD_DATA: "implausible data from the game",
                E_INTERNAL: "the game faulted; the table is off for this session"}

MASK64 = 0xFFFFFFFFFFFFFFFF


class StoreReason(enum.IntEnum):
    """can_store fail reasons (game enum 0x146d30e08). Names only where the enum gives them; 3, 4, 5 are in the enum
    but no write of them was found; 6, 11, 12 are written but unnamed."""
    OK = 0
    INVALID_VEHICLE = 1
    HOT_VEHICLE = 3
    BLOCKED = 4
    STOLEN_VEHICLE = 5
    UNNAMED_6 = 6
    TOO_BIG = 8
    STORAGE_FULL = 9
    UNNAMED_11 = 11
    UNNAMED_12 = 12
    SAFEHOUSE_VEHICLE = 14


def _reason(v: int):
    try:
        return StoreReason(v)
    except ValueError:
        return int(v)


class InventoryError(RuntimeError):
    def __init__(self, status: int, what: str):
        super().__init__(f"inventory.{what}: {_STATUS_TEXT.get(status, 'status')} (status {status})")
        self.status = status


@dataclass(frozen=True)
class Money:
    inventory_id: int
    special: bool          # id class 0xD0: the game's total is the cash slot only
    cash: int
    stash: int
    unnamed_545aa73a: int
    unnamed_3cc9bcdc: int
    unnamed_060676cb: int
    total: int             # the game's own total (+0xb7caa0)


@dataclass(frozen=True)
class OwnedVehicle:
    guid: int              # 128-bit item GUID (hi << 64 | lo)
    item_id: int           # item definition hash; 0 when not read (see flags)
    slot: int
    vehicle_id: int        # decorator 0x45eebd7d on the live car
    estate_id: int         # 0 = not stored in an estate
    car_slot: int          # 0 = not parked in a car slot
    flags: int             # OWNED_ITEM_ID | OWNED_COMPONENT

    @property
    def stored(self) -> bool:
        return self.estate_id != 0


@dataclass(frozen=True)
class StoreAnswer:
    can: bool
    reason: object         # StoreReason, or the raw int for a value the enum does not name

    def __bool__(self) -> bool:
        return self.can


@dataclass(frozen=True)
class Status:
    available: bool
    money_ok: bool = False
    garage_ok: bool = False
    natives_ok: bool = False
    calls: int = 0
    faults: int = 0
    reason: str = ""


# ---------------------------------------------------------------- ctypes mirrors of gta6mod.h
_st = ctypes.c_int


class G6Entity(ctypes.Structure):
    _fields_ = [("lo", ctypes.c_uint64), ("hi", ctypes.c_uint64)]


class G6Money(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("inventory_id", ctypes.c_uint32), ("special", ctypes.c_uint8),
                ("pad", ctypes.c_uint8 * 7), ("cash", ctypes.c_int64), ("stash", ctypes.c_int64),
                ("unnamed_545aa73a", ctypes.c_int64), ("unnamed_3cc9bcdc", ctypes.c_int64),
                ("unnamed_060676cb", ctypes.c_int64), ("total", ctypes.c_int64)]


class G6OwnedVehicle(ctypes.Structure):
    _fields_ = [("guid_lo", ctypes.c_uint64), ("guid_hi", ctypes.c_uint64), ("item_id", ctypes.c_uint32),
                ("slot", ctypes.c_uint32), ("vehicle_id", ctypes.c_uint32), ("estate_id", ctypes.c_uint32),
                ("car_slot", ctypes.c_uint32), ("flags", ctypes.c_uint32)]


class G6InventoryStatus(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("available", ctypes.c_uint32), ("money_ok", ctypes.c_uint32),
                ("garage_ok", ctypes.c_uint32), ("natives_ok", ctypes.c_uint32), ("pad", ctypes.c_uint32),
                ("calls", ctypes.c_uint64), ("faults", ctypes.c_uint64), ("reason", ctypes.c_char * 200)]


_P = ctypes.POINTER
_u32p = _P(ctypes.c_uint32)


class G6InventoryApi(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("abi_major", ctypes.c_uint16), ("abi_minor", ctypes.c_uint16),
                ("status", ctypes.CFUNCTYPE(_st, _P(G6InventoryStatus))),
                ("local_player", ctypes.CFUNCTYPE(_st, _u32p)),
                ("from_ped", ctypes.CFUNCTYPE(_st, _P(G6Entity), _u32p)),
                ("from_id", ctypes.CFUNCTYPE(_st, ctypes.c_uint32)),
                ("money_get", ctypes.CFUNCTYPE(_st, ctypes.c_uint32, ctypes.c_uint32, _P(ctypes.c_int64))),
                ("money_read", ctypes.CFUNCTYPE(_st, ctypes.c_uint32, _P(G6Money))),
                ("owned_vehicles", ctypes.CFUNCTYPE(_st, _P(G6OwnedVehicle), ctypes.c_uint32, _u32p)),
                ("vehicle_id_of", ctypes.CFUNCTYPE(_st, _P(G6Entity), _u32p)),
                ("record_of", ctypes.CFUNCTYPE(_st, _P(G6Entity), _P(G6OwnedVehicle))),
                ("can_store", ctypes.CFUNCTYPE(_st, _P(G6Entity), ctypes.c_uint32, ctypes.c_uint32,
                                               _P(ctypes.c_int32), _P(ctypes.c_int32)))]


def _entity(handle: int) -> G6Entity:
    h = int(handle)
    return G6Entity(h & MASK64, (h >> 64) & MASK64)


def _owned_from(r) -> OwnedVehicle:
    return OwnedVehicle((int(r.guid_hi) << 64) | int(r.guid_lo), int(r.item_id), int(r.slot), int(r.vehicle_id),
                        int(r.estate_id), int(r.car_slot), int(r.flags))


# Every layer method returns (status, value); the module-level API turns a status into None or InventoryError.
class CInventory:
    """The C table (C mock, in-game runtime, or the address _g6 hands out)."""

    def __init__(self, table: G6InventoryApi, mock_dll=None) -> None:
        self.t = table
        self.mock = _CMockControls(mock_dll) if mock_dll is not None and hasattr(mock_dll, "g6_mock_inventory_reset") else None

    @staticmethod
    def check(t):
        return t if t is not None and t.abi_major == INVENTORY_ABI_MAJOR and t.size >= ctypes.sizeof(G6InventoryApi) else None

    @classmethod
    def from_address(cls, addr: int) -> "CInventory | None":
        t = cls.check(G6InventoryApi.from_address(addr)) if addr else None
        return cls(t) if t is not None else None

    def status(self) -> Status:
        s = G6InventoryStatus()
        s.size = ctypes.sizeof(G6InventoryStatus)
        if self.t.status(ctypes.byref(s)) != OK:
            return Status(False, reason="status() failed")
        return Status(bool(s.available), bool(s.money_ok), bool(s.garage_ok), bool(s.natives_ok), int(s.calls),
                      int(s.faults), s.reason.decode("utf-8", "replace"))

    def local_player(self):
        v = ctypes.c_uint32(0)
        st = self.t.local_player(ctypes.byref(v))
        return st, int(v.value)

    def from_ped(self, handle: int):
        v = ctypes.c_uint32(0)
        e = _entity(handle)
        st = self.t.from_ped(ctypes.byref(e), ctypes.byref(v))
        return st, int(v.value)

    def from_id(self, inv_id: int):
        return self.t.from_id(int(inv_id) & 0xFFFFFFFF), None

    def money_get(self, inv_id: int, slot: int):
        v = ctypes.c_int64(0)
        st = self.t.money_get(int(inv_id) & 0xFFFFFFFF, int(slot) & 0xFFFFFFFF, ctypes.byref(v))
        return st, int(v.value)

    def money_read(self, inv_id: int):
        m = G6Money()
        m.size = ctypes.sizeof(G6Money)
        st = self.t.money_read(int(inv_id) & 0xFFFFFFFF, ctypes.byref(m))
        if st != OK:
            return st, None
        return st, Money(int(m.inventory_id), bool(m.special), int(m.cash), int(m.stash), int(m.unnamed_545aa73a),
                         int(m.unnamed_3cc9bcdc), int(m.unnamed_060676cb), int(m.total))

    def owned_vehicles(self):
        found = ctypes.c_uint32(0)
        st = self.t.owned_vehicles(None, 0, ctypes.byref(found))
        if st != OK or found.value == 0:
            return st, []
        cap = int(found.value) + 8   # the list can grow between the two calls
        buf = (G6OwnedVehicle * cap)()
        st = self.t.owned_vehicles(buf, cap, ctypes.byref(found))
        if st != OK:
            return st, []
        return st, [_owned_from(buf[i]) for i in range(min(cap, int(found.value)))]

    def vehicle_id_of(self, handle: int):
        v = ctypes.c_uint32(0)
        e = _entity(handle)
        st = self.t.vehicle_id_of(ctypes.byref(e), ctypes.byref(v))
        return st, int(v.value)

    def record_of(self, handle: int):
        r = G6OwnedVehicle()
        e = _entity(handle)
        st = self.t.record_of(ctypes.byref(e), ctypes.byref(r))
        return st, (_owned_from(r) if st == OK else None)

    def can_store(self, handle: int, estate: int, flag: int):
        can, why = ctypes.c_int32(0), ctypes.c_int32(0)
        e = _entity(handle)
        st = self.t.can_store(ctypes.byref(e), int(estate) & 0xFFFFFFFF, int(flag) & 0xFFFFFFFF, ctypes.byref(can),
                              ctypes.byref(why))
        return st, (StoreAnswer(bool(can.value), _reason(why.value)) if st == OK else None)


class _CMockControls:
    """The C mock's scenario controls (g6_mock_inventory_*), the same methods as ``PyInventory.mock``."""

    def __init__(self, dll) -> None:
        self.dll = dll
        dll.g6_mock_inventory_set_balance.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_int64]
        dll.g6_mock_inventory_add_car.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32]
        dll.g6_mock_inventory_decorate.argtypes = [ctypes.c_uint64, ctypes.c_uint32]
        dll.g6_mock_inventory_store_answer.argtypes = [ctypes.c_int32, ctypes.c_int32]
        dll.g6_mock_inventory_enable.argtypes = [ctypes.c_int32]

    def reset(self) -> None:
        self.dll.g6_mock_inventory_reset()

    def set_balance(self, inv_id: int, slot: int, value: int) -> None:
        self.dll.g6_mock_inventory_set_balance(inv_id, slot, value)

    def clear_cars(self) -> None:
        self.dll.g6_mock_inventory_clear_cars()

    def add_car(self, vehicle_id: int, estate: int = 0, car_slot: int = 0) -> None:
        self.dll.g6_mock_inventory_add_car(vehicle_id, estate, car_slot)

    def decorate(self, handle: int, vehicle_id: int) -> None:
        self.dll.g6_mock_inventory_decorate(int(handle) & MASK64, vehicle_id)

    def store_answer(self, can: bool, reason: int = 0) -> None:
        self.dll.g6_mock_inventory_store_answer(1 if can else 0, int(reason))

    def enable(self, on: bool) -> None:
        self.dll.g6_mock_inventory_enable(1 if on else 0)


class PyInventory:
    """The pure-Python mock: the C mock's rules (runtime/src/mock_backend.c, "mock inventory") behind the same methods.
    ``player_ped`` is a callable giving the mock world's player handle (from_ped answers the local inventory for it).
    Scenario controls: ``.mock`` (reset, set_balance, clear_cars, add_car, decorate, store_answer, enable)."""

    LOCAL = 0xC0000001
    SLOTS = (SLOT_CASH, SLOT_STASH, SLOT_UNNAMED_545AA73A, SLOT_UNNAMED_3CC9BCDC, SLOT_UNNAMED_060676CB)

    def __init__(self, player_ped=lambda: 0x100, in_ui_frame=lambda: False) -> None:
        self._player_ped, self._in_ui_frame = player_ped, in_ui_frame
        self.mock = self
        self.reset()

    # -- scenario controls ---------------------------------------------------------------------------------------
    def reset(self) -> None:
        self.inv = {self.LOCAL: {SLOT_CASH: 1500, SLOT_STASH: 250, SLOT_UNNAMED_545AA73A: 10000},
                    0xC0000002: {SLOT_CASH: 320}}
        self.cars: list[OwnedVehicle] = []
        self.decor: dict[int, int] = {}
        self.enabled, self.answer, self.calls = True, (True, 0), 0
        self.add_car(101)
        self.add_car(102, 0x1001, 0x2001)

    def set_balance(self, inv_id: int, slot: int, value: int) -> None:
        inv_id = self.LOCAL if inv_id == LOCAL_PLAYER else int(inv_id)
        self.inv.setdefault(inv_id, {})[int(slot)] = int(value)

    def clear_cars(self) -> None:
        self.cars = []

    def add_car(self, vehicle_id: int, estate: int = 0, car_slot: int = 0) -> None:
        n = len(self.cars) + 1
        self.cars.append(OwnedVehicle(((0x4755494400000000 | n) << 64) | (0x4D4F434B00000000 | n), 0x4D4F434B + n,
                                      0x6B5ED08C, int(vehicle_id), int(estate), int(car_slot),
                                      OWNED_ITEM_ID | OWNED_COMPONENT))

    def decorate(self, handle: int, vehicle_id: int) -> None:
        self.decor[int(handle) & MASK64] = int(vehicle_id)

    def store_answer(self, can: bool, reason: int = 0) -> None:
        self.answer = (bool(can), int(reason))

    def enable(self, on: bool) -> None:
        self.enabled = bool(on)

    # -- the table -----------------------------------------------------------------------------------------------
    def _gate(self) -> int:
        if self._in_ui_frame():
            return E_NOT_ON_SCRIPT_THREAD
        if not self.enabled:
            return E_NOT_IMPLEMENTED
        self.calls += 1
        return OK

    def _find(self, inv_id: int):
        inv_id = self.LOCAL if inv_id == LOCAL_PLAYER else int(inv_id) & 0xFFFFFFFF
        return inv_id, self.inv.get(inv_id)

    def status(self) -> Status:
        if self.enabled:
            return Status(True, True, True, True, self.calls, 0, "available (mock inventory)")
        return Status(False, True, True, True, self.calls, 0, "disabled: [inventory] enable=0 (mock: enable(False))")

    def local_player(self):
        st = self._gate()
        return st, (self.LOCAL if st == OK else 0)

    def from_ped(self, handle: int):
        st = self._gate()
        if st != OK:
            return st, 0
        return (OK, self.LOCAL) if (int(handle) & MASK64) == (self._player_ped() & MASK64) and handle else (E_NOT_FOUND, 0)

    def from_id(self, inv_id: int):
        st = self._gate()
        return (st if st != OK else (OK if self._find(inv_id)[1] is not None else E_NOT_FOUND)), None

    def money_get(self, inv_id: int, slot: int):
        st = self._gate()
        if st != OK:
            return st, 0
        _, inv = self._find(inv_id)
        return (OK, int(inv.get(int(slot) & 0xFFFFFFFF, 0))) if inv is not None else (E_NOT_FOUND, 0)

    def money_read(self, inv_id: int):
        st = self._gate()
        if st != OK:
            return st, None
        real, inv = self._find(inv_id)
        if inv is None:
            return E_NOT_FOUND, None
        cash, stash, a, b, c = (int(inv.get(s, 0)) for s in self.SLOTS)
        special = (real >> 24) == 0xD0
        return OK, Money(real, special, cash, stash, a, b, c, total(special, cash, stash, a, b, c))

    def owned_vehicles(self):
        st = self._gate()
        return st, (list(self.cars) if st == OK else [])

    def vehicle_id_of(self, handle: int):
        st = self._gate()
        if st != OK:
            return st, 0
        h = int(handle) & MASK64
        return (OK, self.decor.get(h, 0)) if h else (E_NOT_FOUND, 0)

    def record_of(self, handle: int):
        st, vid = self.vehicle_id_of(handle)
        if st != OK or not vid:
            return (st if st != OK else E_NOT_FOUND), None
        for c in self.cars:
            if c.vehicle_id == vid:
                return OK, c
        return E_NOT_FOUND, None

    def can_store(self, handle: int, estate: int, flag: int):
        st = self._gate()
        if st != OK:
            return st, None
        if not (int(handle) & MASK64) or int(flag) not in (0, 1):
            return E_INVALID_ARG, None
        return OK, StoreAnswer(self.answer[0], _reason(self.answer[1]))


def total(special: bool, cash: int, stash: int, a545aa73a: int, b3cc9bcdc: int, c060676cb: int) -> int:
    """The game's total (+0xb7caa0) from the slot counts: cash only for a special (0xD0) inventory, else the sum of the
    five slots with 64-bit wrap-around, as the game's adds."""
    if special:
        return cash
    s = (stash + cash + a545aa73a + b3cc9bcdc + c060676cb) & MASK64
    return s - (1 << 64) if s >> 63 else s


# ---------------------------------------------------------------- module-level API
def _layer(required: bool = True):
    from . import runtime as _rt
    layer = getattr(_rt.current().backend, "inventory", None)
    if layer is None and required:
        raise InventoryError(E_NOT_IMPLEMENTED, "layer")
    return layer


def _value(what: str, result, none_on_missing: bool = False):
    st, value = result
    if st == OK:
        return value
    if none_on_missing and st == E_NOT_FOUND:
        return None
    raise InventoryError(int(st), what)


def _handle(entity) -> int:
    """A Ped / Vehicle wrapper (``.handle``) or a raw 16-byte handle int."""
    return int(getattr(entity, "handle", entity))


def available() -> bool:
    """True when the runtime has the inventory table (API 0.9) and it passed its self-check."""
    layer = _layer(False)
    return layer is not None and layer.status().available


def status() -> Status:
    layer = _layer(False)
    return layer.status() if layer is not None else Status(False, reason="this runtime has no inventory table (older than API 0.9)")


def local() -> int:
    """The local player's inventory id."""
    return _value("local", _layer().local_player())


def from_ped(ped) -> int | None:
    """The inventory id of a ped (``_INVENTORY_GET_INVENTORY_ID_FROM_PED``), or None when it has none."""
    return _value("from_ped", _layer().from_ped(_handle(ped)), True)


def from_id(inv_id: int) -> int | None:
    """``inv_id`` when the game knows that inventory (the game lookup's fallback to another inventory is refused)."""
    st = _layer().from_id(inv_id)[0]
    if st == OK:
        return int(inv_id)
    if st == E_NOT_FOUND:
        return None
    raise InventoryError(int(st), "from_id")


def _inventory(who) -> int:
    """None -> LOCAL_PLAYER; an int -> that inventory id; a ped (``.handle``) -> its inventory."""
    if who is None:
        return LOCAL_PLAYER
    if isinstance(who, int) and not hasattr(who, "handle"):
        return who
    inv = from_ped(who)
    if inv is None:
        raise InventoryError(E_NOT_FOUND, "from_ped")
    return inv


class money:
    """Balances (quantities of CURRENCY_CASH per slot, signed 64-bit)."""

    @staticmethod
    def get(who=None, slot: int = SLOT_CASH) -> int:
        """Quantity of CURRENCY_CASH in ``slot`` of ``who``'s inventory (None = local player, a ped, or an id)."""
        return _value("money.get", _layer().money_get(_inventory(who), slot))

    @staticmethod
    def read(who=None) -> Money:
        """Every balance slot and the game's own total."""
        return _value("money.read", _layer().money_read(_inventory(who)))

    @staticmethod
    def total(who=None) -> int:
        """The game's total (+0xb7caa0): cash only for a special (0xD0) inventory, else five slots summed."""
        return money.read(who).total


class garage:
    """The local player's owned cars (inventory items under slotid_vehicle_storage)."""

    @staticmethod
    def owned_vehicles() -> list[OwnedVehicle]:
        return _value("garage.owned_vehicles", _layer().owned_vehicles())

    @staticmethod
    def vehicle_id_of(vehicle) -> int:
        """Decorator 0x45eebd7d of a car (0 = none): the id its owned record carries."""
        return _value("garage.vehicle_id_of", _layer().vehicle_id_of(_handle(vehicle)), True) or 0

    @staticmethod
    def record_of(vehicle) -> OwnedVehicle | None:
        """The owned record of a live car (its decorator matched against the owned list), or None."""
        return _value("garage.record_of", _layer().record_of(_handle(vehicle)), True)

    @staticmethod
    def can_store(vehicle, estate: int = 0, flag: int = 0) -> StoreAnswer:
        """The game's "can this car be stored" check (FA8911FD693DB08B). estate 0 = any owned estate. ``flag`` (0/1)
        goes to the game's free car-slot finder; its meaning is unknown, keep 0."""
        return _value("garage.can_store", _layer().can_store(_handle(vehicle), estate, flag))
