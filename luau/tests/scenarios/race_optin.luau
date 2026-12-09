--!nonstrict
-- The per-mod status opt-in (m.allowObserved, sdk/docs/race.md "Status opt-in") on a host without allow_unverified.
-- Run: g6_luau_runner sdk\luau\lib sdk\luau\tests\scenarios\race_optin.luau 500 --strict-status --expect-clean
--      --expect-log "PASS race_optin"

local script = require("@gta6/script")
local game = require("@gta6/game")
local route, ai = game.route, game.ai

local rec = route.recording("g6_mock_race_loop")
local ok, err = pcall(function()
	rec:request()
end)
assert(not ok and string.find(tostring(err), "not verified", 1, true), "refused before the opt-in: " .. tostring(err))

local m = game.mod("optin")
assert(m.allowObserved(route.NATIVES) == 7, "seven natives granted")
assert(m.allowObserved(route.NATIVES) == 7, "granting again adds nothing")
rec:request() -- allowed now
assert(not pcall(function()
	ai.clearVehicleTasks(buffer.create(16)) -- not in the grant
end), "a native the mod did not list stays refused")
assert(not pcall(m.allowObserved, 42), "hashes must be strings")

local cleaned = false
m.onStop(function()
	rec:remove() -- the grant still holds during the mod's own cleanup
	cleaned = true
end)
assert(#m.stop() == 0 and cleaned, "stop cleanup ran with the grant")
assert(not pcall(function()
	rec:request()
end), "the grant ends with the mod")

script.log("info", "PASS race_optin")
