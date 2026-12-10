--!nonstrict
-- @gta6/race: race progress, pure functions and a tracker. No game calls (sdk/docs/race.md). Luau twin of
-- sdk/python/gta6mod/race.py: the same arithmetic in the same order, so both give the same events.
--
--   local race = require("@gta6/race")
--   local route = race.Route.new(points, true)        -- points: vectors or {x, y, z}; true = a loop
--   local r = race.RaceProgress.new(route, { "player", "ai1" }, { laps = 3, checkpointEveryM = 200 })
--   r:start(nowMs, positions)                          -- positions: { [racer] = vector }
--   for _, ev in r:update(nowMs, positions) do ... end -- ev.kind: checkpoint, lap, finish, off_route, on_route
--   r:standings()                                      -- racer ids, first place first
--
-- closestIndex / distanceAlong port the game's route arithmetic (read in the 1.0.2.1 handlers; indices are the
-- game's, 0-based): WAYPOINT_RECORDING_GET_CLOSEST_WAYPOINT's search (0x1453532e0) and
-- GET_WAYPOINT_DISTANCE_ALONG_ROUTE (0x1455b0d40). See the Python module for the rules.
-- Differences from Python, by Luau convention: checkpoint numbers in events are 1-based (Python: 0-based),
-- `checkpoints` (point indices) stay the game's 0-based indices, fields are camelCase (timeMs, lapMs, ...).

local race = {}

local FLT_MAX = 3.4028234663852886e38
race.CLOSE_EPS_M = 0.01

local function xyz(p): (number, number, number)
	if typeof(p) == "vector" then
		return p.x, p.y, p.z
	end
	return p[1], p[2], p[3]
end

local function dist(ax: number, ay: number, az: number, bx: number, by: number, bz: number): number
	local dx, dy, dz = ax - bx, ay - by, az - bz
	return math.sqrt(dx * dx + dy * dy + dz * dz)
end

-- ------------------------------------------------------------------ the game's arithmetic
function race.closestIndex(points: { any }, pos, start: number?, stop: number?): number
	local n = #points
	local s, e = math.floor(start or 0), math.floor(stop or -1)
	local span = if e == -1 then -1 else math.max(1, e - s)
	local first = math.max(s, 0)
	local last = if span == -1 then n else math.min(n, first + span)
	local qx, qy, qz = xyz(pos)
	local best, bestD = -1, FLT_MAX
	for i = first, last - 1 do
		local px, py, pz = xyz(points[i + 1])
		local dx, dy, dz = px - qx, py - qy, pz - qz
		local d = dx * dx + dy * dy + dz * dz
		if d < bestD then
			best, bestD = i, d
		end
	end
	return best
end

function race.distanceAlong(points: { any }, index: number): number
	local n = #points
	index = math.floor(index)
	if n == 0 or index < 0 then
		return 0
	end
	local last = math.min(index, n - 1)
	local total = 0
	local ax, ay, az = xyz(points[1])
	for i = 1, last do
		local bx, by, bz = xyz(points[i + 1])
		total += dist(ax, ay, az, bx, by, bz)
		ax, ay, az = bx, by, bz
	end
	return total
end

-- ------------------------------------------------------------------ route geometry
local Route = {}
Route.__index = Route

-- Binary searches over the ascending cum array (Python's bisect_right / bisect_left), returning 0-based positions.
local function bisectRight(a: { number }, x: number): number
	local lo, hi = 0, #a
	while lo < hi do
		local mid = (lo + hi) // 2
		if x < a[mid + 1] then
			hi = mid
		else
			lo = mid + 1
		end
	end
	return lo
end
local function bisectLeft(a: { number }, x: number): number
	local lo, hi = 0, #a
	while lo < hi do
		local mid = (lo + hi) // 2
		if a[mid + 1] < x then
			lo = mid + 1
		else
			hi = mid
		end
	end
	return lo
end

function Route.new(points: { any }, closed: boolean?)
	local pts = {}
	for _, p in points do
		local x, y, z = xyz(p)
		table.insert(pts, { x, y, z })
	end
	if closed and #pts > 2 then
		local a, b = pts[1], pts[#pts]
		if dist(a[1], a[2], a[3], b[1], b[2], b[3]) < race.CLOSE_EPS_M then
			table.remove(pts)
		end
	end
	if #pts < 2 then
		error("a route needs at least 2 points", 2)
	end
	local self = setmetatable({ points = pts, closed = closed == true, seg = {}, cum = { 0 } }, Route)
	local nseg = if self.closed then #pts else #pts - 1
	for i = 1, nseg do
		local a = pts[i]
		local b = pts[if i == #pts then 1 else i + 1]
		local ln = dist(a[1], a[2], a[3], b[1], b[2], b[3])
		table.insert(self.seg, { a, b, ln })
		table.insert(self.cum, self.cum[#self.cum] + ln)
	end
	self.length = self.cum[#self.cum]
	if self.length <= 0 then
		error("a route needs a non-zero length", 2)
	end
	return self
end

function Route:segmentCount(): number
	return #self.seg
end

-- Distance along the route of point `index` (0-based, clamped to the point range).
function Route:pointDistance(index: number): number
	return self.cum[math.min(math.max(math.floor(index), 0), #self.points - 1) + 1]
end

-- The route position `along` metres from the start (wrapped for a loop, clamped otherwise), as a vector.
function Route:pointAt(along: number): vector
	local d = along
	if self.closed then
		d %= self.length
	end
	d = math.min(math.max(d, 0), self.length)
	local i = math.min(math.max(bisectRight(self.cum, d) - 1, 0), #self.seg - 1)
	local s = self.seg[i + 1]
	local a, b, ln = s[1], s[2], s[3]
	local t = if ln <= 0 then 0 else (d - self.cum[i + 1]) / ln
	return vector.create(a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t, a[3] + (b[3] - a[3]) * t)
end

-- (along, offset) of segment i (0-based) for the point q, t clamped to [tLo, tHi].
function Route:_projectSeg(i: number, qx: number, qy: number, qz: number, tLo: number?, tHi: number?): (number, number)
	local s = self.seg[i + 1]
	local a, b, ln = s[1], s[2], s[3]
	if ln <= 0 then
		return self.cum[i + 1], dist(a[1], a[2], a[3], qx, qy, qz)
	end
	local dx, dy, dz = b[1] - a[1], b[2] - a[2], b[3] - a[3]
	local t = ((qx - a[1]) * dx + (qy - a[2]) * dy + (qz - a[3]) * dz) / (ln * ln)
	t = math.min(math.max(t, tLo or 0), tHi or 1)
	local px, py, pz = a[1] + dx * t, a[2] + dy * t, a[3] + dz * t
	return self.cum[i + 1] + ln * t, dist(px, py, pz, qx, qy, qz)
end

-- Nearest point of the whole route: { along, offset, segment } (segment 0-based).
function Route:project(pos)
	local qx, qy, qz = xyz(pos)
	local best
	for i = 0, #self.seg - 1 do
		local along, off = self:_projectSeg(i, qx, qy, qz)
		if best == nil or off < best.offset then
			best = { along = along, offset = off, segment = i }
		end
	end
	return best
end

-- Nearest route point whose distance along lies in [around - back, around + ahead] (around the loop for a closed
-- route), or nil when the window is empty.
function Route:projectWindow(pos, around: number, back: number, ahead: number)
	local qx, qy, qz = xyz(pos)
	local lo, hi = around - math.max(back, 0), around + math.max(ahead, 0)
	local L = self.length
	if self.closed and hi - lo >= L then
		return self:project(pos)
	end
	local shifts = if self.closed then { -1, 0, 1 } else { 0 }
	local best
	for _, k in shifts do
		local aLo, aHi = math.max(lo - k * L, 0), math.min(hi - k * L, L)
		if aLo <= aHi then
			local i0 = math.max(bisectRight(self.cum, aLo) - 1, 0)
			local i1 = math.min(bisectLeft(self.cum, aHi), #self.seg - 1)
			for i = i0, i1 do
				local ln = self.seg[i + 1][3]
				local tLo, tHi
				if ln <= 0 then
					tLo, tHi = 0, 0
				else
					tLo = math.min(math.max((aLo - self.cum[i + 1]) / ln, 0), 1)
					tHi = math.min(math.max((aHi - self.cum[i + 1]) / ln, 0), 1)
				end
				local along, off = self:_projectSeg(i, qx, qy, qz, tLo, tHi)
				if best == nil or off < best.offset
					or (off == best.offset and math.abs(along - around) < math.abs(best.rawAlong - around)) then
					best = { along = if self.closed then along % L else along, rawAlong = along, offset = off, segment = i }
				end
			end
		end
	end
	return best
end

race.Route = Route

-- ------------------------------------------------------------------ the tracker
local RaceProgress = {}
RaceProgress.__index = RaceProgress

-- opts: laps (1), checkpoints (0-based route point indices), checkpointEveryM, offRouteM (25), backM (30),
-- aheadM (120). The lap line (route end; its start on a loop) is always the last checkpoint.
function RaceProgress.new(route, racers: { any }, opts: { [string]: any }?)
	local o = opts or {}
	local laps = o.laps or 1
	if laps < 1 then
		error("laps must be at least 1", 2)
	end
	if laps > 1 and not route.closed then
		error("more than one lap needs a closed route", 2)
	end
	local self = setmetatable({
		route = route, laps = laps, offRouteM = o.offRouteM or 25.0, backM = o.backM or 30.0,
		aheadM = o.aheadM or 120.0, racers = {}, order = {}, startMs = nil, finishedCount = 0,
	}, RaceProgress)
	local L = route.length
	local set: { [number]: boolean } = {}
	for _, i in o.checkpoints or {} do
		local d = route:pointDistance(i)
		if 0 < d and d < L then
			set[d] = true
		end
	end
	local every = o.checkpointEveryM
	if every then
		if every <= 0 then
			error("checkpointEveryM must be positive", 2)
		end
		local k = 1
		while k * every < L - 1e-9 do
			set[k * every] = true
			k += 1
		end
	end
	local cps = {}
	for d in set do
		table.insert(cps, d)
	end
	table.sort(cps)
	table.insert(cps, L)
	self.checkpoints = cps -- distances along a lap, ascending; the last is the lap line
	for idx, r in racers do
		if self.racers[r] then
			error("racer ids must be unique", 2)
		end
		self.racers[r] = {
			racer = r, order = idx, acquired = false, total = 0, best = 0, offset = 0, offRoute = false, laps = 0,
			nextCheckpoint = 1, lapStartMs = 0, lastMs = 0, finished = false, finishMs = nil, place = nil, dnf = false,
			lapTimes = {},
		}
		table.insert(self.order, r)
	end
	return self
end

function RaceProgress:_acquire(st, pos)
	local pr = self.route:project(pos)
	local along = pr.along
	if self.route.closed and along > self.route.length / 2 then
		along -= self.route.length
	end
	st.total, st.best, st.offset, st.acquired = along, along, pr.offset, true
end

function RaceProgress:start(nowMs: number, positions: { [any]: any })
	self.startMs = nowMs
	for _, r in self.order do
		local st = self.racers[r]
		st.lapStartMs, st.lastMs = nowMs, nowMs
		if positions[r] ~= nil then
			self:_acquire(st, positions[r])
		end
	end
end

function RaceProgress:update(nowMs: number, positions: { [any]: any }): { any }
	if self.startMs == nil then
		error("call start() first", 2)
	end
	local now = nowMs
	local events = {}
	local finishes = {}
	local seq = 0
	local route = self.route
	local L = route.length
	local function push(t, st, ev)
		table.insert(events, { t = t, order = st.order, seq = seq, ev = ev })
		seq += 1
	end
	for _, r in self.order do
		local st = self.racers[r]
		local pos = positions[r]
		if st.finished or st.dnf or pos == nil then
			continue
		end
		if not st.acquired then
			self:_acquire(st, pos)
			st.lastMs = now
			continue
		end
		local around = if route.closed then st.total % L else st.total
		local pr = route:projectWindow(pos, around, self.backM, self.aheadM)
		if pr == nil or pr.offset > self.offRouteM then
			local off = if pr ~= nil then pr.offset else math.huge
			st.offset = off
			if not st.offRoute then
				st.offRoute = true
				push(now, st, { kind = "off_route", racer = r, timeMs = now, offset = off })
			end
			st.lastMs = now
			continue
		end
		st.offset = pr.offset
		if st.offRoute then
			st.offRoute = false
			push(now, st, { kind = "on_route", racer = r, timeMs = now, offset = pr.offset })
		end
		local prev, tPrev = st.total, st.lastMs
		local cand
		if route.closed then
			cand = math.floor(prev / L) * L + pr.along
			for _, alt in { cand - L, cand + L } do
				if math.abs(alt - prev) < math.abs(cand - prev) then
					cand = alt
				end
			end
		else
			cand = pr.along
		end
		st.total, st.lastMs = cand, now
		if cand <= st.best then
			continue
		end
		local doneAt = nil
		while not st.finished do
			local thr = st.laps * L + self.checkpoints[st.nextCheckpoint]
			if thr > cand then
				break
			end
			local t = if cand <= prev then now else tPrev + (thr - prev) / (cand - prev) * (now - tPrev)
			t = math.min(math.max(t, tPrev), now)
			local cp = st.nextCheckpoint
			push(t, st, { kind = "checkpoint", racer = r, timeMs = t, lap = st.laps + 1, checkpoint = cp })
			if cp == #self.checkpoints then
				st.laps += 1
				local lapMs = t - st.lapStartMs
				table.insert(st.lapTimes, lapMs)
				st.lapStartMs = t
				st.nextCheckpoint = 1
				push(t, st, { kind = "lap", racer = r, timeMs = t, lap = st.laps, lapMs = lapMs })
				if st.laps >= self.laps then
					st.finished = true
					st.finishMs = t
					doneAt = seq
					seq += 1
				end
			else
				st.nextCheckpoint += 1
			end
		end
		st.best = cand
		if doneAt ~= nil then
			table.insert(finishes, { t = st.finishMs, order = st.order, st = st, seq = doneAt })
		end
	end
	table.sort(finishes, function(a, b)
		if a.t ~= b.t then
			return a.t < b.t
		end
		return a.order < b.order
	end)
	for _, f in finishes do
		self.finishedCount += 1
		f.st.place = self.finishedCount
		table.insert(events, { t = f.t, order = f.order, seq = f.seq,
			ev = { kind = "finish", racer = f.st.racer, timeMs = f.t, lap = f.st.laps, place = f.st.place } })
	end
	table.sort(events, function(a, b)
		if a.t ~= b.t then
			return a.t < b.t
		end
		if a.order ~= b.order then
			return a.order < b.order
		end
		return a.seq < b.seq
	end)
	local out = {}
	for _, e in events do
		table.insert(out, e.ev)
	end
	return out
end

function RaceProgress:dnf(racer)
	local st = self.racers[racer]
	if not st.finished then
		st.dnf = true
	end
end

function RaceProgress:complete(): boolean
	for _, st in self.racers do
		if not st.finished and not st.dnf then
			return false
		end
	end
	return true
end

function RaceProgress:progress(racer): number
	return self.racers[racer].total
end

function RaceProgress:standings(): { any }
	local fin, run, out = {}, {}, {}
	for _, r in self.order do
		local s = self.racers[r]
		if s.finished then
			table.insert(fin, s)
		elseif s.dnf then
			table.insert(out, s)
		else
			table.insert(run, s)
		end
	end
	table.sort(fin, function(a, b)
		if a.finishMs ~= b.finishMs then
			return a.finishMs < b.finishMs
		end
		return a.order < b.order
	end)
	local function prog(s): number
		return if s.acquired then s.total else -math.huge
	end
	table.sort(run, function(a, b)
		if prog(a) ~= prog(b) then
			return prog(a) > prog(b)
		end
		return a.order < b.order
	end)
	local ids = {}
	for _, list in { fin, run, out } do
		for _, s in list do
			table.insert(ids, s.racer)
		end
	end
	return ids
end

function RaceProgress:position(racer): number
	for i, r in self:standings() do
		if r == racer then
			return i
		end
	end
	error("unknown racer", 2)
end

function RaceProgress:nextCheckpointPoint(racer): vector?
	local st = self.racers[racer]
	if st.finished or st.dnf then
		return nil
	end
	return self.route:pointAt(self.checkpoints[st.nextCheckpoint])
end

race.RaceProgress = RaceProgress

return table.freeze(race)
