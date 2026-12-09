--!strict
-- Helpers for the natives named or retyped after the script layer (findings/phase5/32, 34, 36, 38): the entity
-- registry, 2D drawing, ui.objectiveDisplayed, SET_PLAYER_WANTED_LEVEL, the hashed-name natives and relationship
-- groups, on the mock world. Luau twin of sdk/tests/python/test_script_helpers.py (TestScenarioParity): the same
-- calls in the same order, and the mock logs the same lines in both.
-- Run (build.cmd test and CTest use exactly these flags):
--   g6_luau_runner sdk\luau\lib sdk\luau\tests\scenarios\script_helpers.luau 1500 --expect-clean
--     --expect-log "draw rect 0.500 0.080 0.320 0.050 heading 0.0 rgba 0 0 0 160 p0 -1"
--     --expect-log "draw rect 0.250 0.750 0.100 0.200 heading 45.0 rgba 255 0 10 255 p0 -1"
--     --expect-log "draw sprite 0x1 0x2 0.100 0.200 0.300 0.400 heading 0.0 rgba 255 255 255 128 uv 0.000 0.000 1.000 0.500"
--     --expect-log "objective shown: Hold the line (200 ms)" --expect-log "objective cleared"
--     --expect-log "objective shown: Forever (-1 ms)"
--     --expect-log "blackboard hash on 0x100: 0x9f361a6c = 0x1081ee65 (remove timer -1)"
--     --expect-log "decor string on 0x100: 0xbe70acad = 0x88f29488"
--     --expect-log "task react 0x100: to 0x2001 at 1.0 2.0 3.0 reaction 0x88ff21d9 p6 0.50 p7 1.50 p8 2"
--     --expect-log "relationship group added 0xd06c2511" --expect-log "relationship group removed 0xd06c2511"
--     --expect-log "PASS script_helpers"

local script = require("@gta6/script")
local ui = require("@gta6/ui")
local game = require("@gta6/game")

local function refused(f: (...any) -> ...any, ...: any): boolean
	return not pcall(f, ...)
end

script.register("script_helpers", function()
	-- hashOf: a name is joaat-ed, a number is taken mod 2^32
	assert(game.hashOf("adder") == 0xB779A091, "hashOf name")
	assert(game.hashOf(0x100000000 + 0xB779A091) == 0xB779A091, "hashOf number")
	assert(refused(game.hashOf :: any, {}), "hashOf refuses a table")

	-- registry: typed lookups of the mock ids; another type's id, or an unknown id, is nil
	local r = game.registry
	local ped = r.ped(0xA001)
	assert(ped ~= nil and ped:exists(), "registered ped")
	assert(r.ped(0xA002) == nil and r.ped(1) == nil, "a vehicle id or an unknown id is no ped")
	assert(r.vehicle(0xA002) ~= nil and r.vehicle(0xA006) == nil, "vehicle, and a train is no vehicle")
	assert(r.train(0xA006) ~= nil, "train")
	assert(r.prop(0xA003) ~= nil and r.pickup(0xA004) ~= nil and r.weaponPickup(0xA005) ~= nil, "props and pickups")
	assert(r.pickup(0xA005) == nil, "a weapon pickup is no pickup")
	local pp = r.perscharPed(0xA007)
	local viaPed = r.ped(0xA007)
	assert(pp ~= nil and viaPed ~= nil and pp:equals(viaPed), "the ped lookup returns a perschar's ped")
	assert(r.perscharPed(0xA001) == nil, "a ped id is no perschar")
	local pc = r.perschar(0xA007)
	assert(pc ~= nil and buffer.readu32(pc, 0) == 0xA007 and buffer.readu32(pc, 4) == 0x9C000000, "perschar handle lo")
	assert(buffer.readu32(pc, 8) == 0x9C9C, "perschar handle hi")
	assert(r.perschar(0xA001) == nil, "no perschar")
	assert(r.volume(0xA008) == 8 and r.volume(0xA001) == nil, "volume, and -1 is nil")
	assert(r.scenarioPoint(5) ~= nil and r.scenarioPoint(0) == nil, "scenario point")
	assert(refused(r.ped :: any, "some_name"), "a string id is refused")

	-- draw: the mock logs an item when it differs from the last one of its kind
	game.draw.rect(0.5, 0.08, 0.32, 0.05, { 0, 0, 0, 160 })
	game.draw.rect(0.5, 0.08, 0.32, 0.05, { 0, 0, 0, 160 }) -- same item: no second line
	game.draw.rect(0.25, 0.75, 0.1, 0.2, { 300, -5, 10 }, 45, -1) -- clamped by the builder; alpha defaults to 255
	game.draw.spriteWithUv(1, 2, 0.1, 0.2, 0.3, 0.4, { 255, 255, 255, 128 }, { 0, 0, 1, 0.5 })
	assert(refused(game.draw.rect :: any, 0, 0, 1, 1, { 1, 2 }), "a two-value colour is refused")
	assert(refused(game.draw.spriteWithUv :: any, 1, 2, 0, 0, 1, 1, { 1, 2, 3 }, { 0, 0, 1 }), "three uv values are refused")

	-- objective: displayed until PRINT's time runs out (or CLEAR); a negative time has no timeout in the mock
	assert(not ui.objectiveDisplayed(), "nothing displayed yet")
	ui.objective("Hold the line", 200)
	assert(ui.objectiveDisplayed(), "displayed after objective()")
	script.wait(100)
	assert(ui.objectiveDisplayed(), "still displayed at 100 ms")
	script.wait(150)
	assert(not ui.objectiveDisplayed(), "gone after 200 ms")
	ui.objective("Forever", -1)
	script.wait(300)
	assert(ui.objectiveDisplayed(), "no timeout")
	ui.clearObjective()
	assert(not ui.objectiveDisplayed(), "cleared")

	-- SET_PLAYER_WANTED_LEVEL through the player ped
	game.player.setWanted(3)
	assert(game.player.wantedLevel() == 3, "wanted 3")
	game.player.setWanted(0)
	assert(game.player.wantedLevel() == 0, "wanted cleared")

	-- hashed-name natives
	local me = game.player.ped()
	me:setBlackboardHash("mood", "angry", -1)
	assert(not me:decorSetString("g6_tag", "on"), "an unregistered decorator is refused")
	game.decor.register("g6_tag", 4)
	assert(me:decorSetString("g6_tag", "on"), "registered with type 4")
	me:taskReact(ped, vector.create(1, 2, 3), "react_flee", 0.5, 1.5, 2)

	-- relationship groups
	local group = game.world.addRelationshipGroup("g6_group")
	assert(group == game.hashOf("g6_group"), "group hash written back")
	assert(game.world.addRelationshipGroup(0) == nil, "name 0 fails")
	game.world.removeRelationshipGroup(group :: number)

	script.log("info", "PASS script_helpers")
end)
