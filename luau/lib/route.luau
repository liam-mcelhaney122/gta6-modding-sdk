--!nonstrict
-- @gta6/route: waypoint recordings (route.recording), the game's streamed route polylines by 32-bit hash. Luau twin
-- of sdk/python/gta6mod/game/route.py; slot layouts read from the 1.0.2.1 handlers (sdk/docs/race.md).
--
--   local route = require("@gta6/route")
--   local rec = route.recording(0x298BC818)        -- a hash, or a name (joaat-ed lower-case)
--   if rec:load(5000) then                         -- waits (call from a script)
--       local pts = rec:points()                   -- { vector }
--       local i = rec:closest(pos)                 -- nearest point index (0-based, the game's) or nil
--   end
--
-- CLOSEST_WAYPOINT has two slots nativedb lacks: start and end index (raw 64-bit slots the handler reads 32 bits
-- wide; end -1 = to the last point). Every native here is observed: a real backend refuses it unless
-- allow_unverified is on or the mod opted in (m.allowObserved(route.NATIVES)). None of this has run in game (G-132).

local names = require("@gta6/names")
local native = require("@gta6/native")
local script = require("@gta6/script")

local route = {}

-- The natives this module calls, by name and hash (for m.allowObserved).
route.NATIVES = table.freeze({
	["TASK.REQUEST_WAYPOINT_RECORDING"] = "9EEFB62EB27B5792",
	["TASK.GET_IS_WAYPOINT_RECORDING_LOADED"] = "CB4E8BE8A0063C5D",
	["TASK.REMOVE_WAYPOINT_RECORDING"] = "FF1B8B4AA1C25DC8",
	["TASK.WAYPOINT_RECORDING_GET_NUM_POINTS"] = "5343532C01A07234",
	["TASK.WAYPOINT_RECORDING_GET_COORD"] = "2FB897405C90B361",
	["TASK.WAYPOINT_RECORDING_GET_CLOSEST_WAYPOINT"] = "B629A298081F876F",
	["TASK.GET_WAYPOINT_DISTANCE_ALONG_ROUTE"] = "A5B769058763E497",
})

route.MAX_POINTS = 0xFFFF -- the game stores the count as a u16

local function hashOf(v: string | number): number
	if typeof(v) == "string" then
		return native.joaat(v)
	elseif typeof(v) == "number" then
		return v % 4294967296
	end
	error("expected a recording name (string) or hash (number), got " .. typeof(v), 3)
end

local Recording = {}
Recording.__index = Recording

function route.recording(recording: string | number)
	return setmetatable({ hash = hashOf(recording) }, Recording)
end

function Recording:request()
	names.task.requestWaypointRecording(self.hash)
end

function Recording:isLoaded(): boolean
	return names.task.getIsWaypointRecordingLoaded(self.hash)
end

function Recording:remove()
	names.task.removeWaypointRecording(self.hash)
end

-- Request and wait until loaded (blocks the calling script); on timeout remove the request and return false.
function Recording:load(timeoutMs: number?): boolean
	self:request()
	local deadline = script.now() + math.max(0, timeoutMs or 5000)
	while not self:isLoaded() do
		if script.now() >= deadline then
			self:remove()
			return false
		end
		script.wait(0)
	end
	return true
end

-- Number of points, or nil when the recording is not loaded.
function Recording:pointCount(): number?
	local ok, count = names.task.waypointRecordingGetNumPoints(self.hash)
	if not ok then
		return nil
	end
	if count < 0 or count > route.MAX_POINTS then
		error(`recording {self.hash}: implausible point count {count}`, 2)
	end
	return count
end

-- Point `index` (0-based), or nil when out of range or not loaded.
function Recording:point(index: number): vector?
	local ok, v = names.task.waypointRecordingGetCoord(self.hash, index)
	return if ok then v else nil
end

-- Every point in order ({} when not loaded); errors if a point inside the count cannot be read.
function Recording:points(): { vector }
	local count = self:pointCount() or 0
	local out = {}
	for i = 0, count - 1 do
		local p = self:point(i)
		if p == nil then
			error(`recording {self.hash}: point {i} of {count} not readable`, 2)
		end
		table.insert(out, p)
	end
	return out
end

-- Index of the point nearest `pos` among start .. stop (-1: to the last point), or nil.
function Recording:closest(pos: vector, start: number?, stop: number?): number?
	local ok, idx = names.task.waypointRecordingGetClosestWaypoint(self.hash, pos, start or 0, stop or -1)
	return if ok then idx else nil
end

-- Route length from point 0 to point `index` (0 when not loaded).
function Recording:distanceAlong(index: number): number
	return names.task.getWaypointDistanceAlongRoute(self.hash, index)
end

route.Recording = Recording

return table.freeze(route)
