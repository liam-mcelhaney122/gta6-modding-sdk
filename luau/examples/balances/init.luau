--!strict
-- balances: print the local player's money and owned cars (read only, API 0.9, sdk/docs/inventory.md).
-- Luau twin of sdk/examples/python/balances.py: the same lines, logged only when the report changes.
-- Offline (mock inventory: cash 1500, stash 250, slot 545AA73A 10000, two owned cars):
--   g6_luau_runner sdk\luau\lib sdk\luau\examples\balances\init.luau 1000
-- Nothing here was checked in the game: slot names and that these are the HUD's numbers are open.

local game = require("@gta6/game")
local inventory = require("@gta6/inventory")

local REPORT_MS = 5000

local m = game.mod("balances")
local last = ""

local function reportLines(): { string }
	local st = inventory.status()
	if not st.available then
		return { "inventory unavailable: " .. st.reason }
	end
	local b = inventory.money.read()
	local lines = {
		string.format("inventory 0x%08X: cash %d, stash %d, 545AA73A %d, 3CC9BCDC %d, 060676CB %d, total %d%s", b.inventoryId,
			b.cash, b.stash, b.unnamed545aa73a, b.unnamed3cc9bcdc, b.unnamed060676cb, b.total,
			if b.special then " (special inventory: total is cash only)" else ""),
	}
	local cars = inventory.garage.ownedVehicles()
	table.insert(lines, string.format("owned cars: %d", #cars))
	for _, c in cars do
		local where = if c.stored
			then string.format("estate 0x%X, car slot 0x%X", c.estateId, c.carSlot)
			else "not in an estate"
		table.insert(lines, string.format("  vehicle id %d, item 0x%08X, %s", c.vehicleId, c.itemId, where))
	end
	local car = game.player.vehicle()
	if car then
		local rec = inventory.garage.recordOf(car.handle)
		local can, why = inventory.garage.canStore(car.handle)
		table.insert(lines, string.format("this car: %s; can store: %s",
			if rec then string.format("owned, vehicle id %d", rec.vehicleId) else "not an owned car",
			if can then "yes" else "no (" .. why .. ")"))
	end
	return lines
end

m.every(REPORT_MS, function()
	local lines = reportLines()
	local text = table.concat(lines, "\n")
	if text ~= last then
		last = text
		for _, line in lines do
			m.log(line)
		end
	end
end)
