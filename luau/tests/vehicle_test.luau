--!strict
-- @gta6/vehicle and @gta6/drivetrain on foot (no scenario events; run by the tests\*.luau loop of build.cmd):
-- the shape of the answers, refusals while on foot, hold rules that need no vehicle. sdk/docs/vehicle.md.
local game = require("@gta6/game")
local vehicle = require("@gta6/vehicle")
local drivetrain = require("@gta6/drivetrain")

local failures: { string } = {}
local function check(ok: boolean, what: string)
	if not ok then
		table.insert(failures, what)
		game.log("check failed: " .. what, "error")
	end
end

check(vehicle.available(), "vehicle layer available (API 0.6)")
check(vehicle.inPlay(), "in play")
check(vehicle.seat() == "none" and vehicle.playerVehicleId() == 0, "on foot")
local s = vehicle.read()
check(s.bound and s.inPlay and s.seat == "none" and s.vehicleId == 0 and s.why == "on_foot", "read on foot: " .. s.why)
check(s.vehicleType == 4294967295, "no vehicle type")
check(not vehicle.isAircraft(0) and not vehicle.cinematicCameraActive(), "aircraft / cinematic")
check(game.player.vehicleState().why == "on_foot", "game.player.vehicleState")
check(game.vehicle == vehicle and game.drivetrain == drivetrain, "game re-exports the modules")

check(drivetrain.available(), "drivetrain available in the mock")
local r, st = drivetrain.read()
check(r == nil and st == "invalid argument", "no reading on foot: " .. st)
local ok, why = drivetrain.setGear(2)
check(not ok and why == "invalid argument", "no target on foot: " .. why)
local status = drivetrain.status()
check(status.available and status.hooks == "off" and status.reason == "" and status.liveVehicles == 0, "status on foot")
check(drivetrain.bit("gear") == 1 and drivetrain.bit("shiftTime") == 64, "target bits")
check(not pcall(drivetrain.bit, "nope"), "unknown target refused")
check(drivetrain.REVERSE == -1 and math.abs(drivetrain.RAD_TO_RPM - 9.549296) < 1e-9, "constants")
check(not pcall(drivetrain.clampReverse, "sideways"), "clampReverse mode checked")
local sent = drivetrain.send({ clear = 127 })
check(sent, "clear-only send on foot does nothing and succeeds")

local m = game.mod("vt")
local h = m.drivetrain()
check(not h:setGear(2), "a hold on foot is refused")
check(h:active() and h.lastStatus == "invalid argument", "but stays held until released")
check(#h:held() == 1 and h:held()[1] == "gear", "held list")
check(not pcall(h.release, h, "nope"), "unknown kind refused")
h:release()
check(not h:active(), "released")
check(game.player.drivetrain() == game.player.drivetrain(), "one player hold")

game.vibrate(100, 0.25)

local done = false
m.loop(function()
	if game.now() >= 480 and not done then
		done = true
		if #failures == 0 then
			m.log("PASS vehicle_test")
		end
	end
end)
