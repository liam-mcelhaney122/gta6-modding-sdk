--!strict
-- Holds on the mock car from Luau (sdk/docs/vehicle.md): refresh without the mod calling again, release, m.stop,
-- the vehicle change rule, Vehicle:drivetrain, the clutch-exactly-0 rule, pause and the passenger seat:
-- g6_luau_runner sdk\luau\lib sdk\luau\tests\scenarios\vehicle.luau 4000 --vehicle driver@96 --pedal 1@96 --pause 1@2000 --pause 0@2496 --vehicle passenger@2800 --vehicle driver@3008 --vehicle exit@3504
local game = require("@gta6/game")
local dt = game.drivetrain

local m = game.mod("t")
local other = game.mod("t2")   -- its hold is released by other.stop()
local failures: { string } = {}
local function check(ok: boolean, what: string)
	if not ok then
		table.insert(failures, what)
		m.error("check failed: " .. what)
	end
end

local h = game.player.drivetrain()
local oh = other.drivetrain()
local done = false
m.loop(function()
	local t = game.now()
	if t == 112 then
		check(game.vehicle.seat() == "driver", "driver at 96")
		local v = game.player.vehicle()
		check(v ~= nil, "player.vehicle() agrees")
		if v then
			check(v:drivetrain() == v:drivetrain(), "one hold per vehicle")
			check(v:drivetrain():read() ~= nil, "Vehicle:drivetrain reads while the player drives it")
		end
		check(h:setGear(2), "hold gear 2")
	elseif t == 1008 then
		local r = h:read()
		check(r ~= nil and r.liveTargets == 1, "held target refreshed by the script layer")
		check(r ~= nil and r.gear == 2 and r.minGearIndex == 2 and r.maxGearIndex == 2, "gear 2 pinned")
		check(h:setClutch(1) and h:setGear(4), "pin gear 4 with the clutch held closed")
	elseif t == 1504 then
		local r = h:read()
		check(r ~= nil and r.targetGear == 4 and r.gear ~= 4 and r.shifting, "no shift while the clutch is not exactly 0")
		check(h:setClutch(0), "open the clutch")
	elseif t == 1904 then
		local r = h:read()
		check(r ~= nil and r.gear == 4 and not r.shifting, "the shift engaged once the clutch was 0")
		check(oh:setThrottle(0.3), "another mod's hold")
		h:release("clutch")
		local r2 = h:read()
		check(r2 ~= nil and r2.liveTargets == bit32.bor(1, 4), "clutch released at once; gear and throttle live")
	elseif t == 2208 then
		check(game.vehicle.read().why == "game_paused" and game.vehicle.seat() == "none", "paused")
		check(h:read() == nil, "no reading while paused")
		check(h:active(), "still held while paused")
	elseif t == 2912 then
		check(game.vehicle.seat() == "passenger" and h:active() and h.lastStatus == "invalid argument", "passenger: held, refused")
	elseif t == 3200 then
		local r = h:read()
		check(r ~= nil and bit32.band(r.liveTargets, 1) == 1, "driver again: the hold applies again")
		other.stop()
		check(not oh:active(), "stop() released that mod's hold")
		local r2 = h:read()
		check(r2 ~= nil and bit32.band(r2.liveTargets, 4) == 0, "its throttle target dropped at once")
	elseif t == 3904 and not done then
		done = true
		check(not h:active() and h.lost == "the player left the vehicle", "dropped on exit: " .. h.lost)
		check(dt.status().liveVehicles == 0, "nothing live once the last refresh lapsed")
		if #failures == 0 then
			m.log("PASS vehicle")
		end
	end
end)
