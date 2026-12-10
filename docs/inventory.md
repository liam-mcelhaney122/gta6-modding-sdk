# Inventory, money and owned cars (API 0.9, read only)

`g6_host_api.inventory` (`g6_inventory_api` in `include/gta6mod/gta6mod.h`) lets a mod read the player's money and
owned cars. Python: `gta6mod.inventory` (`money`, `garage`). Luau: `@gta6/inventory` (`.money`, `.garage`). C: the
table itself, `g6_inventory_get(api)`.

Evidence: `findings/economy/00_player_balance_re_report.md` (sections 1, 2, 6, 7; called **E** below),
`findings/economy/02_transaction_ops_native.md` (**E2**), `findings/garage/00_car_inventory_re_report.md` (1, 2, 5, 7;
**G**) and `findings/garage/01_storage_details.md` (**G1**). Build values, their provenance and the code pins:
`runtime/loader/src/inventory_consts.hpp`. **Nothing here has run in the game** (section 9).

There is no write path. Giving or taking money or cars goes through the game's inventory transactions, whose op
layout is not known yet (E section 4(b)); that is another piece of work.

## 1. What a mod gets

| Python | Luau | C | answer |
|---|---|---|---|
| `inventory.local()` | `inventory.localPlayer()` | `local_player` | the local player's inventory id |
| `inventory.from_ped(ped)` | `inventory.fromPed(ped)` | `from_ped` | a ped's inventory id, or None / nil |
| `inventory.from_id(id)` | `inventory.fromId(id)` | `from_id` | the id when the game has that inventory, else None / nil |
| `money.get(who, slot)` | `money.get(who, slot)` | `money_get` | CURRENCY_CASH in one slot (int64) |
| `money.read(who)` | `money.read(who)` | `money_read` | every balance slot and the game's own total |
| `money.total(who)` | `money.total(who)` | `money_read(...).total` | the game's total |
| `garage.owned_vehicles()` | `garage.ownedVehicles()` | `owned_vehicles` | the local player's owned cars |
| `garage.vehicle_id_of(car)` | `garage.vehicleIdOf(car)` | `vehicle_id_of` | decorator `0x45eebd7d` of a live car (0 = none) |
| `garage.record_of(car)` | `garage.recordOf(car)` | `record_of` | the owned record of a live car, or None / nil |
| `garage.can_store(car, estate, flag)` | `garage.canStore(car, estate, flag)` | `can_store` | can + fail reason |
| `inventory.status()`, `available()` | same | `status` | available, self-check parts, calls, faults, reason |

`who` is `None`/`nil` (the local player), an inventory id, or a ped (Python: a `Ped`; Luau: its 16-byte handle).
`car` is a vehicle script handle (Python `Vehicle`, Luau 16-byte buffer, C `g6_entity*`).

## 2. Model

- **Money is not one integer.** A balance is the quantity of the inventory item `CURRENCY_CASH` (`0x7c407083`) in one
  inventory **slot**; quantities are signed 64-bit (E section 0, 2). Each protagonist has an inventory, named by a
  32-bit **inventory id** whose top byte is its class (`0xB0`, `0xC0`, `0xD0` seen; E section 2).
- **Slots** (all hold CURRENCY_CASH):

  | constant | hash | what is known |
  |---|---|---|
  | `SLOT_CASH` | `0x96f2de61` | feeds telemetry `CashBal`; the only slot in a special inventory's total. Real name unknown |
  | `SLOT_STASH` | `0xa1768710` | feeds `StashBal`. Real name unknown |
  | `SLOT_UNNAMED_545AA73A` | `0x545aa73a` | a parent slot; with 060676CB the telemetry `AccBal` |
  | `SLOT_UNNAMED_060676CB` | `0x060676cb` | in the total |
  | `SLOT_UNNAMED_3CC9BCDC` | `0x3cc9bcdc` | in the total (read beside 545AA73A) |
  | `SLOT_UNNAMED_54A4FBDB` | `0x54a4fbdb` | not in the total (one metric reads it) |
  | `SLOT_CURRENCY` | `0xce548cf5` | joaat `slotid_currency`; not in the total |

  CASH and STASH are named after the telemetry fields only (E section 2, [derived]); the HUD link is open.
- **Total** = the title's own `+0xb7caa0`: for a **special** inventory (id class `0xD0`) the cash slot alone, else
  cash + stash + 545AA73A + 3CC9BCDC + 060676CB, summed with 64-bit wrap-around as the game's `add` instructions do.
  E calls the special class "0xB0/0xD0"; E2 corrects it to 0xD0 only, and the pinned bytes (`+0xb7cb40`) agree with E2.
- **Owned cars** are inventory items under the local player's `slotid_vehicle_storage` (`0x54952067`), child
  container `0x6b5ed08c`, each with a 0x40-byte "vehicle" component (G section 0, 2). A record holds: the item GUID
  (item +0x20/+0x28, [derived]), the item id (`[item+0x38]+0x28`), the item's slot (+0x40), and from the component
  the **vehicle id** (+0x14, equal to decorator `0x45eebd7d` on the live car), the **estate id** (+0x28, 0 = not in
  an estate) and the **car slot** (+0x0c). The other nine component fields, the plate, colours, mods and the model
  are not in the record or not established (G section 2.2, 6) and are not exposed. `flags` says which parts were read:
  `OWNED_ITEM_ID` (the item has the vehicle item vtable `0x6396980`), `OWNED_COMPONENT` (the component has the vtable
  `0x655d0b0`).
- **record_of(car)**: DECOR_GET_INT(car, `0x45eebd7d`), then the owned record with that vehicle id. It searches the
  owned list only; a car stored in an estate container but missing from that list (G section 2.4 leaves open whether
  both are always populated) answers None.
- **can_store(car, estate, flag)** wraps the unnamed native `FA8911FD693DB08B` (slot layout read in its handler
  `+0x445cd60`: estate key, the vehicle handle, a flag, an out byte). `estate` 0 = every estate the character owns.
  `flag` (0/1) is passed to the free car-slot finder `+0x2b21da0`; its meaning is unknown: keep 0. Fail reasons
  (enum `0x146d30e08`), named only where the enum names them:

  | value | name | written when (G section 3) |
  |---|---|---|
  | 0 | ok | |
  | 1 | InvalidVehicle | the entity is not a vehicle |
  | 3, 4, 5 | HotVehicle, Blocked, StolenVehicle | in the enum; no write found |
  | 6 | unnamed | vehicle attribute `0x8c570222` == `0xbcd8a25f` |
  | 8 | TooBig | category path |
  | 9 | StorageFull | |
  | 11 | unnamed | attribute `0x8c570222` is `0x6cfddd3e` or `0x2147f71c` |
  | 12 | unnamed | `+0x24e35b0(vehicle ecs id)` |
  | 14 | SafehouseVehicle | the car has decorator `safehousevehicle` |

  Python: `StoreReason` (other values come back as plain ints); Luau: `"ok"`, `"too_big"`, `"unnamed_12"`, ... or
  `"reason_<n>"`.

## 3. Rules (the runtime's, kept by the mocks)

- **Thread.** Every call except `status()` runs game code and must come from a **script tick** (the game script
  thread inside a script fiber), the same rule as a native. Elsewhere: `G6_E_NOT_ON_SCRIPT_THREAD` (Python raises
  `InventoryError`, Luau errors; a Luau UI frame callback errors before the call). Why: GetItemCountInSlot builds a
  TLS-dependent scope object (`+0x4fa9690` reads TLS+0x1448) and frees memory; the id lookup `+0xb44d50` used by the
  owned-car walk takes a lock; the three natives are natives. `status()` is safe on any thread.
- **Inventory ids.** `G6_INV_LOCAL_PLAYER` (0) is the local player ped's inventory found as the game's own local
  getters do (`[+0xab56e38]+0x9c` -> `+0x50ab0d0`). Any other id goes through the game's lookup `+0x1b16390`, which
  **falls back to the local player's inventory** (and then to the value of `+0x7ed1698`) when the id is unknown; the
  runtime re-reads the found inventory's id (vtable slot 1, after checking the vtable lies in `.rdata` and the slot in
  `.text`) and answers `G6_E_NOT_FOUND` on a mismatch, so a wrong id never reads another character's money.
- **Owned cars are the local player's.** The iterator `+0x2b22a80` takes the local character row (`+0x2b22440`); no
  call lists another character's cars. A missing row or container lists nothing (the iterator does not say which).
- **Errors.** `G6_E_NOT_FOUND` (no player, no such inventory, not an owned car, a ped without inventory),
  `G6_E_INVALID_ARG`, `G6_E_BAD_DATA` (more than 1024 owned items: implausible), `G6_E_NOT_IMPLEMENTED` (unavailable),
  `G6_E_INTERNAL` (the game faulted). Python returns None for the "can miss" lookups (`from_ped`, `from_id`,
  `record_of`) and raises `InventoryError(status)` otherwise; Luau returns nil / errors the same way.
- **Precision (Luau).** Balances are int64 in the game and doubles in Luau: exact up to 2^53.

## 4. The runtime (`[inventory]` in gta6mod_runtime.ini)

`runtime/loader/src/inventory.cpp`, bound in init step 4e2 (after the native table is verified):

1. **Self-check** (E section 7 item 6, G section 7 item 7). 24 whole function bodies are compared byte for byte at
   their RVAs (equal bytes at the same RVA also fix every rip-relative call and global they name): the balance
   readers and total, the special test, the ped and id lookups, the owned-vehicle iterator and its helpers, the item
   and component vtable methods, and the three natives' handlers. Three vtable slots must hold base + RVA (the
   component's GetType, the vehicle item's GetItemId and GetExtraData), and the two globals must lie in `.data`. The
   three natives must be in the native table with a verified handler. Any difference keeps the whole table off;
   `status()` names the first difference and which part failed (`money_ok`, `garage_ok`, `natives_ok`).
2. **Calls.** Each game function is called through a never-inlined thunk inside `__try`. A caught exception turns the
   table off for the session (`G6_E_INTERNAL`, `status().faults`): a fault inside game code can leave a lock held,
   so retrying is not safe. Natives go through the runtime's own invoker (`native_invoke_hash`: script thread,
   identity, single-player guard, verified handler).
3. **`[inventory] enable=1`** (default). `0` turns the table off (`G6_E_NOT_IMPLEMENTED`, reason in `status()`).
   Unlike the drivetrain nothing is patched: the table only calls the game's own read functions.

## 5. Offline: the mocks

The C mock (`gta6mod_mock.dll`, `runtime/src/mock_backend.c`, "mock inventory") and its Python twin
(`gta6mod.inventory.PyInventory`, used by `runtime.use_mock()`) share these rules:

- inventories `0xC0000001` (the local player; `LOCAL_PLAYER` resolves to it) and `0xC0000002`; other ids are not found;
- balances: local cash 1500, stash 250, 545AA73A 10000, the rest 0 -> total **11750**; `0xC0000002` cash 320; a `0xD0`
  id made with `set_balance` is special (total = cash);
- `from_ped`: the mock world's player ped (handle lo `0x100`) -> `0xC0000001`, other handles not found;
- owned cars: vehicle ids 101 (not in an estate) and 102 (estate `0x1001`, car slot `0x2001`). Item ids
  (`0x4D4F434C`, ...) and GUIDs are **mock values** ("MOCK"), never game data;
- `vehicle_id_of`/`record_of` answer decorators set with `decorate(handle, vehicle_id)`; `can_store` answers
  `store_answer(can, reason)` (default: can, ok);
- refused inside a UI frame (as a native is); `enable(False)` makes the table unavailable.

Controls: C `g6_mock_inventory_reset / set_balance / clear_cars / add_car / decorate / store_answer / enable`
(declared in gta6mod.h); Python `backend.inventory.mock.<same names>` on both mocks.

## 6. Examples

`examples/python/balances.py` and its Luau twin `luau/examples/balances/init.luau` log the balances, the owned cars
and, in a car, its owned record and the store answer; the same lines in both (tests: `tests/python/test_inventory.py`,
`luau/build.cmd`, CMake `luau_example_balances`).

## 7. Compatibility

The table is appended at the end of `g6_host_api` (API 0.9). `g6_inventory_get` checks the host table's size first,
so a plugin built against 0.9 loads on a 0.8 runtime and gets NULL (`tests/c/inventory_check.c`). The record and
money structs have fixed layouts within inventory ABI 1.x (`tests/c/headers_check.cpp` pins them; new fields would
come with new functions).

## 8. Tests

| test | what |
|---|---|
| `runtime/loader/tests/inventory_test.cpp` | pure parts; the self-check on a fake image (a changed byte per group, a wrong vtable slot, a missing native, enable=0); the table on fake game functions (thread rule, the id lookup's fallback refused, balances, owned cars, record_of, can_store's slot layout); the record reader on fake memory; with `G6_DUMP`, the 24 pins and 3 vtable slots against `game_scarlett_master.exe` |
| `tests/c/inventory_check.c` | the C ABI against the C mock, and a 0.9 plugin on a 0.8 host table |
| `tests/python/test_inventory.py` | one contract against both mocks; the ctypes mirrors; the example's lines |
| `luau/tests/inventory_test.luau` | `@gta6/inventory` against the C mock |

## 9. Live checks (all open; gap G-133)

1. `money.get()` equals the cash on the HUD, and changes by the price after a purchase.
2. `money.read()`: which HUD areas (bank, stash) the slots 545AA73A, 060676CB, 3CC9BCDC, A1768710 are.
3. `inventory.local()` equals `inventory.from_ped(player)`, and `from_id` of that id succeeds (shows that the ped's
   inventory is in the manager's table that `+0x1b16390` searches).
4. Per-character ids: `from_id(0xC0000001..0xC0000008)` with each protagonist active.
5. `garage.owned_vehicles()` lists the cars the game's garage menu shows (count, estates).
6. `garage.record_of(car)` on a car just taken out of a garage, and None on a street car.
7. `garage.can_store` at a full garage (9) and with a big vehicle (8).
8. A session of calls every tick with `status().faults == 0`.
