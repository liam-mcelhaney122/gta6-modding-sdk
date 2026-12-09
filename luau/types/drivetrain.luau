--!strict
-- Type stub of the host module @gta6/drivetrain (sdk/luau/host/g6_luau.cpp, kDrivetrainLib). The host never loads
-- this file; sdk/luau/analyze.cmake gives it to luau-analyze in place of the C functions. Contract: sdk/docs/vehicle.md.
-- Setters are one-shot (refresh them every tick, or use the holds of @gta6/game) and return ok, status
-- ("ok", "invalid argument", "not available on this host", ...). vehicle: nil / 0 = the player's vehicle.

export type Reading = {
	valid: boolean,
	uncertain: number,
	gear: number,
	targetGear: number,
	gearIndex: number,
	targetGearIndex: number,
	gearCount: number,
	reverseIndex: number,
	firstForwardIndex: number,
	minGearIndex: number,
	maxGearIndex: number,
	forwardGears: number,
	ratios: { number },
	finalDrive: number,
	overallRatio: number,
	engineRadS: number,
	engineRpm: number,
	redlineRadS: number,
	idleRadS: number,
	revLimitRadS: number,
	clutchMode: number,
	clutchEngagement: number,
	clutchPosition: number,
	clutchTarget: number,
	throttle: number,
	shiftTimerS: number,
	continuousRatio: boolean,
	shifting: boolean,
	engineCount: number,
	liveTargets: number,
}

-- hooks: "off" | "pending" | "installing" | "live" | "failed" | "removed"
export type Status = {
	available: boolean,
	hooks: string,
	liveVehicles: number,
	lostRestores: number,
	faults: number,
	appliedGear: number,
	appliedClutch: number,
	appliedThrottle: number,
	appliedEngine: number,
	appliedShift: number,
	upshiftBlocked: number,
	unmatched: number,
	ownerMismatch: number,
	prestepCalls: number,
	throttleCalls: number,
	clutchCalls: number,
	upshiftCalls: number,
	reason: string,
}

export type Spec = {
	set: number?,
	clear: number?,
	lapseMs: number?,
	gear: number?,
	clutch: number?,
	throttleMode: number?,
	throttleValue: number?,
	throttleMin: number?,
	throttleMax: number?,
	reverseClamp: number?,
	limiterRadS: number?,
	limiterBandRadS: number?,
	engineMode: number?,
	engineRadS: number?,
	engineMatchGear: number?,
	engineOffsetRadS: number?,
	shiftTimeS: number?,
}

local drivetrain = {}
drivetrain.REVERSE = -1
drivetrain.RAD_TO_RPM = 9.549296

-- True when the runtime accepts reads and targets (status().available).
function drivetrain.available(): boolean
	error("type stub")
end

function drivetrain.read(_vehicle: number?): (Reading?, string)
	error("type stub")
end

function drivetrain.status(): Status
	error("type stub")
end

-- One set_targets call: set / clear are bit masks (drivetrain.bit("gear") ...).
function drivetrain.send(_spec: Spec, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.clear(_vehicle: number?): (boolean, string)
	error("type stub")
end

-- Drop the named targets now ("gear", "clutch", "throttle", "limiter", "reverseClamp", "engine", "shiftTime"); nil = all.
function drivetrain.release(_kinds: { string }?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.bit(_kind: string): number
	error("type stub")
end

function drivetrain.setGear(_gear: number, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.setClutch(_engagement: number, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.setThrottle(_value: number, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.scaleThrottle(_scale: number, _lo: number?, _hi: number?, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.setLimiter(_limitRadS: number, _bandRadS: number?, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.setLimiterRpm(_limitRpm: number, _bandRpm: number?, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

-- mode: "forward" (default), "all" or "off"
function drivetrain.clampReverse(_mode: string?, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.setEngine(_radS: number, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.setEngineRpm(_rpm: number, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.matchGear(_gear: number, _offsetRadS: number?, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

function drivetrain.setShiftTime(_seconds: number, _lapseMs: number?, _vehicle: number?): (boolean, string)
	error("type stub")
end

return drivetrain
