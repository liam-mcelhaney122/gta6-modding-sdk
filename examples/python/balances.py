"""Balances: prints the local player's money and owned cars (read only, API 0.9, sdk/docs/inventory.md).

Every REPORT_MS it reads every balance slot and the game's own total, lists the owned cars, and, when the player
sits in a car, which owned record that car is and whether the game would store it. A report is logged only when it
differs from the last one.

Offline run (mock inventory: cash 1500, stash 250, slot 545AA73A 10000, two owned cars):

    python -m gta6mod run sdk/examples/python/balances.py --ms 1000

Twin of sdk/luau/examples/balances. Nothing here was checked in the game: the slot names and that these numbers are
the HUD's are open (sdk/docs/inventory.md, "Live checks").
"""
from gta6mod import inventory
from gta6mod.game import Mod, player
from gta6mod.inventory import garage, money

REPORT_MS = 5000

m = Mod("balances")
last = {"lines": None}


def report_lines() -> list[str]:
    st = inventory.status()
    if not st.available:
        return [f"inventory unavailable: {st.reason}"]
    b = money.read()
    lines = [f"inventory 0x{b.inventory_id:08X}: cash {b.cash}, stash {b.stash}, "
             f"545AA73A {b.unnamed_545aa73a}, 3CC9BCDC {b.unnamed_3cc9bcdc}, 060676CB {b.unnamed_060676cb}, "
             f"total {b.total}" + (" (special inventory: total is cash only)" if b.special else "")]
    cars = garage.owned_vehicles()
    lines.append(f"owned cars: {len(cars)}")
    for c in cars:
        where = f"estate 0x{c.estate_id:X}, car slot 0x{c.car_slot:X}" if c.stored else "not in an estate"
        lines.append(f"  vehicle id {c.vehicle_id}, item 0x{c.item_id:08X}, {where}")
    car = player.vehicle()
    if car:
        rec = garage.record_of(car)
        ans = garage.can_store(car)
        why = ans.reason.name.lower() if hasattr(ans.reason, "name") else f"reason_{ans.reason}"   # as the Luau twin
        lines.append(f"this car: {'owned, vehicle id %d' % rec.vehicle_id if rec else 'not an owned car'}; "
                     f"can store: {'yes' if ans.can else 'no (' + why + ')'}")
    return lines


@m.every(REPORT_MS)
def report():
    lines = report_lines()
    if lines != last["lines"]:
        last["lines"] = lines
        for line in lines:
            m.log(line)
