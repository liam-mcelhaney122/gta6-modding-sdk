--!strict
-- ui.busySpinner (G-087) and @gta6/datastore (G-121) on the mock world: the Luau twin of
-- sdk/tests/python/test_ui_feedback.py. The mock world logs what its handlers did.
-- Run (build.cmd test and CTest use exactly these flags):
--   g6_luau_runner sdk\luau\lib sdk\luau\tests\scenarios\ui_feedback.luau 800 --expect-clean
--     --expect-log "busyspinner: Saving..." --expect-log "busyspinner off"
--     --expect-log "datastore: add container 0x69D6EAA4 under root = id 1" --expect-log "datastore: id 2 = 42.5"
--     --expect-log "datastore: removed id 1 (6 entries)" --expect-log "PASS ui_feedback"

local script = require("@gta6/script")
local ui = require("@gta6/ui")
local N = require("@gta6/natives")
local datastore = require("@gta6/datastore")

script.register("ui_feedback", function()
	-- busy spinner: on with text, a second text replaces it, off
	assert(not ui.busySpinnerIsOn(), "off at start")
	ui.busySpinner("Saving...")
	assert(ui.busySpinnerIsOn(), "on after SET")
	ui.busySpinner("Saving again")
	ui.busySpinnerOff()
	assert(not ui.busySpinnerIsOn(), "off after OFF")
	assert(not pcall(function()
		(ui.busySpinner :: any)({})
	end), "a table is refused")

	-- keys: case-sensitive joaat (findings 37)
	assert(datastore.key("ScriptDatastoreRoot") == datastore.ROOT_KEY, "root key")
	assert(datastore.key("playerInfo") == 0x87697C48, "playerInfo")
	assert(datastore.key("wantedInfo") == 0xF790A7D4, "wantedInfo")
	assert(datastore.key("myModHud") == 0x69D6EAA4, "myModHud")
	assert(not pcall(datastore.key, "a.b"), "a dotted key is refused")

	-- containers and values
	local hud = datastore.container("myModHud") -- id 1
	assert(datastore.container("myModHud") == hud, "cached")
	local speed = hud:addFloat("speed", 1.5) -- id 2
	local lap = hud:addInt("lap", 3) -- id 3
	local shown = hud:addBool("visible", true) -- id 4
	local best = hud:container("best"):addInt("ms", -1) -- ids 5, 6
	assert(hud:addInt("lap") == lap, "an add is cached")
	assert(not pcall(function()
		hud:addFloat("lap")
	end), "a key keeps its kind")
	assert(best:path() == "ScriptDatastoreRoot.myModHud.best.ms", "path")
	speed:set(42.5)
	lap:set(4)
	shown:set(false)
	best:set(0xFFFFFFFF)
	assert(N.DATABINDING.DATABINDING_READ_INT(lap.id) == 4, "read int")
	assert(N.DATABINDING._DATABINDING_READ_DATA_BOOL(shown.id) == 0, "read bool")
	assert(N.DATABINDING.DATABINDING_READ_INT(best.id) == -1, "u32 range kept as 32 bits")
	assert(not pcall(function()
		lap:set(1.5)
	end), "an int entry refuses a fraction")

	hud:remove() -- the container, its three values, the nested container and its value
	assert(not pcall(function()
		speed:set(1)
	end), "a removed container's entry is refused")
	hud:remove() -- a second remove does nothing
	script.wait(50)
	script.log("info", "PASS ui_feedback")
end)
