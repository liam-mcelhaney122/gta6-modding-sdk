--!strict
-- drivetrain_probe: what a manual-transmission mod does with the SDK alone (no offsets, no hooks of its own). Luau twin
-- of sdk/examples/python/drivetrain_probe.py (same log lines). Docs: sdk/docs/vehicle.md.
-- While the player drives (driver seat, not an aircraft, in play) it reads the drivetrain every tick and logs it every
-- 500 ms; 1 s after the player started driving it holds gear 2 for 3 s (with a short rumble), then opens the clutch,
-- revs the engine for 500 ms and closes the clutch over 300 ms. On foot, as a passenger, in an aircraft or paused it
-- does nothing and holds nothing. Its targets are held by m.drivetrain() and released when it leaves the car or stops.
-- In the game the drivetrain is off until its first live check ([drivetrain] enable=0): it logs
-- "drivetrain unavailable: ..." and waits.
-- Offline: g6_luau_runner sdk\luau\lib sdk\luau\examples\drivetrain_probe\init.luau 7000 --vehicle passenger@496 --vehicle driver@1008 --pedal 0.5@1008 --vehicle exit@6496

local game = require("@gta6/game")

local m = game.mod("dtprobe")
local dt = m.drivetrain()
local phase, waiting, t0, at, nextLog, unavailable = "wait", "", 0, 0, 0, false

local function gearText(g: number): string
	return if g == -1 then "R" elseif g == 0 then "N" else tostring(g)
end

local function rpm(r): string
	return string.format("%.0f rpm", r.engineRpm)
end

local function report(r, t: number)
	m.log(string.format("+%d ms: gear %s -> %s, %s, clutch %.2f (mode %d), throttle %.2f, shift timer %.2f", t - t0,
		gearText(r.gear), gearText(r.targetGear), rpm(r), r.clutchEngagement, r.clutchMode, r.throttle, r.shiftTimerS))
end

m.loop(function()
	local s = game.player.vehicleState()
	local t = game.now()
	if s.seat ~= game.Seat.DRIVER then
		local what = if not s.inPlay then "not in play" elseif s.seat == game.Seat.NONE then "on foot" else (string.gsub(s.seat, "_", " "))
		if what ~= waiting then
			waiting = what
			m.log("waiting: " .. what)
		end
		if dt:active() then
			dt:release()
			m.log("targets released")
		end
		if phase ~= "done" then
			phase = "wait"
		end
		return
	end
	waiting = ""
	local r = dt:read()
	if r == nil then
		if not unavailable then
			unavailable = true
			local reason = dt:status().reason
			m.log("drivetrain unavailable: " .. (if reason ~= "" then reason else "no reading"))
		end
		return
	end
	if phase == "wait" then
		phase, t0, at, nextLog = "drive", t, t + 1000, t + 500
		m.log(string.format("driving: gear %s, %s (idle %.0f, limit %.0f), %d forward gears", gearText(r.gear), rpm(r),
			r.idleRadS * game.drivetrain.RAD_TO_RPM, r.revLimitRadS * game.drivetrain.RAD_TO_RPM, r.forwardGears))
		return
	end
	if t >= nextLog and phase ~= "done" then
		nextLog += 500
		report(r, t)
	end
	if phase == "drive" and t >= at then
		dt:setGear(2)
		game.vibrate(120, 0.5)
		m.log("holding gear 2 for 3000 ms")
		phase, at = "hold", t + 3000
	elseif phase == "hold" and t >= at then
		dt:release("gear")
		m.log(string.format("gear 2 released: in gear %s, %d instant-upshift calls blocked", gearText(r.gear), dt:status().upshiftBlocked))
		dt:setClutch(0)
		m.log("clutch open")
		phase, at = "open", t + 200
	elseif phase == "open" and t >= at then
		dt:setThrottle(1)
		m.log("revving from " .. rpm(r))
		phase, at = "rev", t + 500
	elseif phase == "rev" and t >= at then
		dt:release("throttle")
		m.log("revved to " .. rpm(r))
		phase, at = "close", t
	elseif phase == "close" then
		local e = math.min(1, (t - at) / 300)
		dt:setClutch(e)
		if e >= 1 then
			dt:release("clutch")
			m.log(string.format("clutch closed: gear %s, %s", gearText(r.gear), rpm(r)))
			m.log("probe done")
			phase = "done"
		end
	end
end, "probe")
