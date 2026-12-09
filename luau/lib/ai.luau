--!nonstrict
-- @gta6/ai: AI driving (ai.drive) over the hash-named 1.0.2.1 handlers. Luau twin of sdk/python/gta6mod/game/ai.py
-- (the slot layouts, defaults and what is not wrapped are documented there and in sdk/docs/race.md).
--
--   local ai = require("@gta6/ai")
--   ai.racerSetup(driver)
--   ai.followRecording(driver, car, rec, { startIndex = 0 })
--   ai.overridePlaybackSpeed(car, 25)
--   ai.driveToCoord(driver, car, vector.create(x, y, z), 22.35)
--   ai.clearVehicleTasks(car)
--
-- Peds and vehicles may be @gta6/game wrappers or raw 16-byte handle buffers. Driving styles and flags are raw
-- ints: no bit is confirmed; STYLE_* are values read at script sites, named after where they were read.
-- Every native here is observed (m.allowObserved(ai.NATIVES) or allow_unverified). Not run in game (gap G-132).

local names = require("@gta6/names")
local native = require("@gta6/native")

local ai = {}

ai.NATIVES = table.freeze({
	["TASK.TASK_VEHICLE_DRIVE_TO_COORD"] = "E2A2AA2F659D77A7",
	["TASK.TASK_VEHICLE_FOLLOW_WAYPOINT_RECORDING"] = "3123FAA6DB1CF7ED",
	["TASK.TASK_VEHICLE_DRIVE_WANDER"] = "480142959D337D00",
	["TASK.SET_DRIVE_TASK_CRUISE_SPEED"] = "5C9B84BD7D31D908",
	["TASK.SET_DRIVE_TASK_DRIVING_STYLE"] = "DACE1BE37D88AF67",
	["TASK.VEHICLE_WAYPOINT_PLAYBACK_OVERRIDE_SPEED"] = "121F0593E0A431D7",
	["TASK.VEHICLE_WAYPOINT_PLAYBACK_USE_DEFAULT_SPEED"] = "5CEB25A7D2848963",
	["TASK.VEHICLE_WAYPOINT_PLAYBACK_PAUSE"] = "8A4E6AC373666BC5",
	["TASK.VEHICLE_WAYPOINT_PLAYBACK_RESUME"] = "DC04FCAA7839D492",
	["TASK.GET_VEHICLE_WAYPOINT_PROGRESS"] = "9824CFF8FC66E159",
	["TASK._CLEAR_VEHICLE_TASKS"] = "141BC64C8D7C5529",
	["PED.SET_DRIVER_RACING_MODIFIER"] = "DED5AF5A0EA4B297",
	["PED.SET_DRIVER_ABILITY"] = "B195FFA8042FC5C3",
	["PED.SET_DRIVER_AGGRESSIVENESS"] = "A731F608CA104E3C",
})

ai.STYLE_ACTIVITY_RACER = 0xAB00 -- SET_DRIVE_TASK_DRIVING_STYLE in 9edaab12 func_44dcd (racer setup)
ai.STYLE_ACTIVITY_FOLLOW = 0x2204 -- follow-recording slot 5 in 9edaab12 func_d7763
ai.STYLE_FREEWAY_WANDER = 0x00100017 -- TASK_VEHICLE_DRIVE_WANDER slot 5 in freewaychallenge

local function h(x)
	if type(x) == "table" and x.handle ~= nil then
		return x.handle
	end
	return x
end

local function hashOf(v: string | number): number
	if typeof(v) == "string" then
		return native.joaat(v)
	end
	return v % 4294967296
end

-- TASK_VEHICLE_DRIVE_TO_COORD (12 slots). opts: drivingFlags (slot 9, raw, 0), stopRange (slot 10, 1.0), p7 (slot
-- 7: 2 adds internal flag 0x400, 0), straightLineDist (slot 11, -1.0: negative becomes 20.0). Slot 8 is never read.
function ai.driveToCoord(ped, vehicle, coord: vector, speed: number, opts: { [string]: any }?)
	local o = opts or {}
	names.task.vehicleDriveToCoord(h(ped), h(vehicle), coord, speed, o.p7 or 0, 0, o.drivingFlags or 0,
		o.stopRange or 1.0, o.straightLineDist or -1.0)
end

-- TASK_VEHICLE_FOLLOW_WAYPOINT_RECORDING (24 slots). opts: startIndex (0; -1 also sets flag bit 2), drivingStyle
-- (0x2204), flags (0), p8 (-1), p9 (-1.0, assumption), p10 (false, assumption), stoppingDist (2.0), p19 (30),
-- p23 (-1.0). Defaults are the activity library's site (9edaab12 func_d7763).
function ai.followRecording(ped, vehicle, recording: string | number, opts: { [string]: any }?)
	local o = opts or {}
	local start = o.startIndex or 0
	local flags = o.flags or 0
	if start == -1 then
		flags = bit32.bor(flags, 2)
	end
	names.task.vehicleFollowWaypointRecording(h(ped), h(vehicle), hashOf(recording), o.drivingStyle or ai.STYLE_ACTIVITY_FOLLOW,
		start, flags, o.p8 or -1, o.p9 or -1.0, o.p10 == true, o.stoppingDist or 2.0, 0, 0, 0.0, -1, 0, 0, 0,
		o.p19 or 30, 0.0, 0, 0.0, o.p23 or -1.0)
end

-- TASK_VEHICLE_DRIVE_WANDER: speed (float), style (raw, freewaychallenge passes 0x00100017), slot 6 read as a bool.
function ai.wander(ped, vehicle, speed: number, drivingStyle: number?, p6: boolean?)
	names.task.vehicleDriveWander(h(ped), h(vehicle), speed, drivingStyle or ai.STYLE_FREEWAY_WANDER, if p6 then 1 else 0)
end

-- Reaches the drive task only when `ped` drives a vehicle that has one (handler 0x1444c2d50 -> 0x1444eef40).
function ai.setCruiseSpeed(ped, speed: number)
	names.task.setDriveTaskCruiseSpeed(h(ped), speed)
end

function ai.setDrivingStyle(ped, style: number)
	names.task.setDriveTaskDrivingStyle(h(ped), style)
end

function ai.overridePlaybackSpeed(vehicle, speed: number)
	names.task.vehicleWaypointPlaybackOverrideSpeed(h(vehicle), speed)
end

function ai.useDefaultPlaybackSpeed(vehicle)
	names.task.vehicleWaypointPlaybackUseDefaultSpeed(h(vehicle))
end

function ai.pausePlayback(vehicle)
	names.task.vehicleWaypointPlaybackPause(h(vehicle))
end

function ai.resumePlayback(vehicle)
	names.task.vehicleWaypointPlaybackResume(h(vehicle))
end

-- GET_VEHICLE_WAYPOINT_PROGRESS: an int (the recording point reached, by the GTA V reading; not confirmed).
function ai.playbackProgress(vehicle): number
	return names.task.getVehicleWaypointProgress(h(vehicle))
end

function ai.clearVehicleTasks(vehicle)
	names.task.clearVehicleTasks(h(vehicle))
end

-- The driver part of 9edaab12 func_44dcd: racing modifier, ability, aggressiveness 1.0, then style 0xAB00. The 18
-- ped config flags that function also sets are not applied (meaning not established).
function ai.racerSetup(ped, opts: { [string]: any }?)
	local o = opts or {}
	local p = h(ped)
	names.ped.setDriverRacingModifier(p, o.racingModifier or 1.0)
	names.ped.setDriverAbility(p, o.ability or 1.0)
	names.ped.setDriverAggressiveness(p, o.aggressiveness or 1.0)
	names.task.setDriveTaskDrivingStyle(p, o.style or ai.STYLE_ACTIVITY_RACER)
end

return table.freeze(ai)
