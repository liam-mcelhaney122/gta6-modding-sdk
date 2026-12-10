--!strict
-- vehicle_spawner: spawn a vehicle in front of the player, seat them in it, and keep the vehicle they
-- are in repaired (Luau twin of sdk/examples/python/vehicle_spawner.py).
-- Offline: g6_luau_runner sdk\luau\lib sdk\luau\examples\vehicle_spawner\init.luau 3000 --press INPUT_CONTEXT_SECONDARY@496 --damage 150@2000

local game = require("@gta6/game")

-- Config: a GTA VI input action (sdk/docs/api/controls.md). Default pad buttons: sdk/docs/api/control_bindings.md (no keyboard defaults in this build).
local KEY_SPAWN = game.Control.CONTEXT_SECONDARY -- D-pad left (PAD_LLEFT) in all three layouts
-- A GTA VI vehicle model with script evidence (tier A, findings/phase5/42_spawning.md §7): the `native` script
-- library compares GET_ENTITY_MODEL with its 64-bit key 0xC63881012176A9D4 (G-131).
local MODEL = "enduro"
local REPAIR_MS = 1000

local m = game.mod("vehicle_spawner")

m.onKey(KEY_SPAWN, function()
	local ped = game.player.ped()
	local veh = game.Vehicle.spawn(MODEL, ped:offset(0, 5, 0), ped:heading())
	if veh == nil then
		m.warn(`could not spawn {MODEL}`)
		return
	end
	ped:putInto(veh)
	m.log(`spawned {MODEL} and seated the player`)
end)

m.every(REPAIR_MS, function()
	local veh = game.player.vehicle()
	if veh == nil then
		return
	end
	local before = veh:health()
	if before < veh:maxHealth() then
		veh:repair()
		m.log(`repaired vehicle ({before} -> {veh:health()})`)
	end
end)
