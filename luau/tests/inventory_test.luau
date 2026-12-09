--!strict
-- @gta6/inventory against the C mock's fake inventory (run by the tests\*.luau loop of build.cmd): balances, the
-- game's total, ids, owned cars, a car with no owned record, canStore's default answer. sdk/docs/inventory.md, "Mock".
local game = require("@gta6/game")
local inventory = require("@gta6/inventory")

local money = inventory.money
local garage = inventory.garage

local failures: { string } = {}
local function check(ok: boolean, what: string)
	if not ok then
		table.insert(failures, what)
		game.log("check failed: " .. what, "error")
	end
end

check(inventory.available(), "inventory table available (API 0.9)")
local st = inventory.status()
check(st.available and st.moneyOk and st.garageOk and st.nativesOk, "status: " .. st.reason)
check(inventory.localPlayer() == 0xC0000001, "local inventory id")
check(inventory.fromId(0xC0000002) == 0xC0000002 and inventory.fromId(0xC0000007) == nil, "fromId")
check(inventory.fromPed(game.player.ped().handle) == 0xC0000001, "fromPed(player)")

check(money.get() == 1500, "cash")
check(money.get(nil, inventory.SLOT_STASH) == 250, "stash")
check(money.get(0xC0000002) == 320, "another inventory")
check(money.get(game.player.ped().handle) == 1500, "by ped")
local m = money.read()
check(m.inventoryId == 0xC0000001 and not m.special and m.cash == 1500 and m.unnamed545aa73a == 10000, "read")
check(m.total == 11750 and money.total() == 11750, "total")
check(not pcall(money.get, 0xC0000007), "unknown inventory is an error")
check(not pcall(money.get, -1), "bad id refused")

local cars = garage.ownedVehicles()
check(#cars == 2 and cars[1].vehicleId == 101 and cars[2].vehicleId == 102, "owned cars")
check(not cars[1].stored and cars[2].stored and cars[2].estateId == 0x1001 and cars[2].carSlot == 0x2001, "stored")
check(buffer.len(cars[1].guid) == 16, "guid is 16 bytes")
check(cars[1].flags == inventory.OWNED_ITEM_ID + inventory.OWNED_COMPONENT, "flags")

local car = buffer.create(16)
buffer.writeu32(car, 0, 0x200)
check(garage.vehicleIdOf(car) == 0 and garage.recordOf(car) == nil, "a car with no decorator")
local can, why = garage.canStore(car)
check(can and why == "ok", "canStore default: " .. why)
check(not pcall(garage.canStore, car, 0, 2), "flag 0 or 1")

local mod = game.mod("it")
local done = false
mod.loop(function()
	if game.now() >= 480 and not done then
		done = true
		if #failures == 0 then
			mod.log("PASS inventory_test")
		end
	end
end)
