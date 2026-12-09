--!nonstrict
-- @gta6/race (pure progress) and @gta6/route / @gta6/ai / @gta6/blip against the runner's mock world
-- (sdk/docs/race.md). The pure cases mirror sdk/tests/python/test_race.py with the same expected values.
-- Run: g6_luau_runner sdk\luau\lib sdk\luau\tests\race_test.luau 3000 --press 51@480 --expect-clean --expect-log "PASS race_test"

local script = require("@gta6/script")
local game = require("@gta6/game")
local race = require("@gta6/race")
local names = require("@gta6/names")
local route, ai, blip = game.route, game.ai, game.blip

local function near(a: number, b: number, eps: number?): boolean
	return math.abs(a - b) < (eps or 1e-6)
end

local function line(n: number)
	local pts = {}
	for i = 0, n - 1 do
		table.insert(pts, { i * 10.0, 0.0, 0.0 })
	end
	return pts
end
local SQUARE = { { 0, 0, 0 }, { 100, 0, 0 }, { 100, 100, 0 }, { 0, 100, 0 } }

-- ------------------------------------------------------------------ the game's arithmetic
local pts = line(10)
assert(race.closestIndex(pts, { 34, 1, 0 }) == 3, "closest")
assert(race.closestIndex(pts, { 35, 0, 0 }) == 3, "first minimum wins")
assert(race.closestIndex(pts, { 90, 0, 0 }, 2, 5) == 4, "window 2..4")
assert(race.closestIndex(pts, { 90, 0, 0 }, 2, 2) == 2, "span max(1, 0)")
assert(race.closestIndex(pts, { 90, 0, 0 }, 5, 1) == 5, "end before start: span 1")
assert(race.closestIndex(pts, { 0, 0, 0 }, 5, -1) == 5, "-1: to the last point")
assert(race.closestIndex(pts, { 95, 0, 0 }, -3, 5) == 7, "negative start keeps its span")
assert(race.closestIndex({}, { 0, 0, 0 }) == -1, "empty")
assert(race.closestIndex(line(5), { 0, 0, 0 }, 5, -1) == -1, "empty window")
local dpts = { { 0, 0, 0 }, { 3, 4, 0 }, { 3, 4, 12 }, { 3, 4, 12 } }
assert(race.distanceAlong(dpts, 1) == 5 and race.distanceAlong(dpts, 2) == 17, "distanceAlong")
assert(race.distanceAlong(dpts, 99) == 17 and race.distanceAlong(dpts, -1) == 0, "distanceAlong clamps")

-- ------------------------------------------------------------------ route geometry
local closedDup = table.clone(SQUARE)
table.insert(closedDup, { 0, 0, 0 })
local sq = race.Route.new(closedDup, true)
assert(#sq.points == 4 and sq.length == 400, "closed route drops the duplicate end")
local p = sq:pointAt(450)
assert(p.x == 50 and p.y == 0, "pointAt wraps")
p = sq:pointAt(-50)
assert(p.x == 0 and p.y == 50, "pointAt wraps backwards")
local hair = race.Route.new({ { 0, 0, 0 }, { 100, 0, 0 }, { 100, 6, 0 }, { 0, 6, 0 } })
assert(hair:project({ 20, 3.5, 0 }).along > 150, "global projection takes the near return leg")
local w = hair:projectWindow({ 20, 3.5, 0 }, 15, 30, 60)
assert(near(w.along, 20) and near(w.offset, 3.5), "window keeps the outward leg")
w = sq:projectWindow({ 0, 5, 0 }, 10, 30, 60)
assert(near(w.along, 395), "window wraps behind the line")

-- ------------------------------------------------------------------ progress tracker
local function onSquare(speed: number, start: number?)
	return function(t: number)
		return sq:pointAt((start or 0) + speed * t / 1000)
	end
end
local function drive(r, t0: number, t1: number, paths)
	local evs = {}
	local t = t0
	while t < t1 do
		t += 100
		local pos = {}
		for k, f in paths do
			pos[k] = f(t)
		end
		for _, e in r:update(t, pos) do
			table.insert(evs, e)
		end
	end
	return evs
end

do -- laps, checkpoints and finish
	local r = race.RaceProgress.new(sq, { "a" }, { laps = 2, checkpointEveryM = 100 })
	assert(#r.checkpoints == 4 and r.checkpoints[4] == 400, "checkpoints")
	r:start(0, { a = vector.create(0, 0, 0) })
	local evs = drive(r, 0, 9000, { a = onSquare(100) })
	local cps, laps, fin = {}, {}, {}
	for _, e in evs do
		if e.kind == "checkpoint" then
			table.insert(cps, `{e.checkpoint}/{e.lap}`)
		elseif e.kind == "lap" then
			table.insert(laps, `{e.lap}:{math.floor(e.lapMs + 0.5)}`)
		elseif e.kind == "finish" then
			table.insert(fin, `{e.racer}:{e.place}:{math.floor(e.timeMs + 0.5)}`)
		end
	end
	assert(table.concat(cps, " ") == "1/1 2/1 3/1 4/1 1/2 2/2 3/2 4/2", "checkpoint order " .. table.concat(cps, " "))
	assert(table.concat(laps, " ") == "1:4000 2:4000", "lap times " .. table.concat(laps, " "))
	assert(table.concat(fin, " ") == "a:1:8000", "finish")
	assert(r:complete() and r:nextCheckpointPoint("a") == nil, "complete")
end

do -- start behind the line
	local r = race.RaceProgress.new(sq, { "a" })
	r:start(0, { a = sq:pointAt(-20) })
	assert(near(r:progress("a"), -20, 1e-4), "behind the line")
	local fin
	for _, e in drive(r, 0, 5000, { a = onSquare(100, -20) }) do
		if e.kind == "finish" then
			fin = e
		end
	end
	assert(math.floor(fin.timeMs + 0.5) == 4200, "420 m at 100 m/s")
end

do -- two finishes in one update, ordered by interpolated time
	local r = race.RaceProgress.new(sq, { "slow", "fast" })
	local slow, fast = onSquare(100, 100), onSquare(160)
	r:start(0, { slow = slow(0), fast = fast(0) })
	drive(r, 0, 2400, { slow = slow, fast = fast })
	local fin = {}
	for _, e in r:update(3100, { slow = slow(3100), fast = fast(3100) }) do
		if e.kind == "finish" then
			table.insert(fin, `{e.racer}:{e.place}:{math.floor(e.timeMs + 0.5)}`)
		end
	end
	assert(table.concat(fin, " ") == "fast:1:2500 slow:2:3000", "interpolated order " .. table.concat(fin, " "))
end

do -- off route, back on route, shortcut
	local r = race.RaceProgress.new(sq, { "a" }, { offRouteM = 10 })
	r:start(0, { a = vector.create(0, 0, 0) })
	r:update(100, { a = vector.create(50, 0, 0) })
	local evs = r:update(200, { a = vector.create(60, 40, 0) })
	assert(#evs == 1 and evs[1].kind == "off_route" and near(evs[1].offset, 40), "off route")
	assert(#r:update(300, { a = vector.create(70, 30, 0) }) == 0, "no second off-route event")
	evs = r:update(400, { a = vector.create(80, 2, 0) })
	assert(#evs == 1 and evs[1].kind == "on_route" and near(r:progress("a"), 80), "back on route")
	evs = r:update(500, { a = vector.create(5, 100, 0) })
	assert(#evs == 1 and evs[1].kind == "off_route" and near(r:progress("a"), 80), "shortcut does not count")
end

do -- standings, DNF
	local r = race.RaceProgress.new(sq, { "a", "b", "c" }, { laps = 3 })
	r:start(0, { a = vector.create(0, 0, 0), b = vector.create(0, 0, 0) })
	r:update(100, { a = vector.create(10, 0, 0), b = vector.create(20, 0, 0) })
	assert(table.concat(r:standings(), ",") == "b,a,c", "standings")
	r:dnf("b")
	assert(table.concat(r:standings(), ",") == "a,c,b" and r:position("a") == 1, "dnf last")
end

assert(not pcall(race.RaceProgress.new, race.Route.new(line(3)), { "a" }, { laps = 2 }), "laps need a loop")
assert(not pcall(race.RaceProgress.new, sq, { "a", "a" }), "unique ids")

-- ------------------------------------------------------------------ wrappers on the mock (inside a script: they wait)
local done = false
script.register("race_test.wrappers", function()
	local rec = route.recording("g6_mock_race_sprint")
	assert(not rec:isLoaded() and rec:pointCount() == nil and rec:closest(vector.create(0, 0, 0)) == nil, "not loaded")
	assert(rec:load(1000), "load")
	assert(rec:pointCount() == 30, "30 points")
	local p3 = rec:point(3)
	assert(p3 ~= nil and p3.y == -1960, "point 3")
	assert(rec:point(30) == nil and rec:point(-1) == nil, "out of range")
	local q = vector.create(-1000, -1956, 15)
	assert(rec:closest(q) == 3 and rec:closest(q, 10, 12) == 10 and rec:closest(q, 30, -1) == nil, "closest")
	assert(near(rec:distanceAlong(4), 40, 1e-4), "distanceAlong")
	assert(not route.recording(0x12345678):load(200), "unknown recording times out")

	local ped, veh = game.registry.ped(0xA103), game.registry.vehicle(0xA113)
	veh:setPosition(rec:point(0))
	ped:putInto(veh)
	ai.racerSetup(ped)
	ai.followRecording(ped, veh, rec.hash, { startIndex = 0 })
	ai.overridePlaybackSpeed(veh, 50)
	game.wait(1008)
	assert(ai.playbackProgress(veh) == 5, "progress at 50 m/s " .. ai.playbackProgress(veh))
	ai.pausePlayback(veh)
	local y = veh:position().y
	game.wait(496)
	assert(veh:position().y == y, "paused")
	ai.resumePlayback(veh)
	ai.useDefaultPlaybackSpeed(veh)
	ai.setCruiseSpeed(ped, 10)
	y = veh:position().y
	game.wait(1008)
	assert(near(veh:position().y - y, 10.08, 1e-3), "cruise speed")
	ai.clearVehicleTasks(veh)
	assert(ai.playbackProgress(veh) == -1 and veh:speed() == 0, "cleared")
	rec:remove()
	assert(not rec:isLoaded(), "removed")

	local b = blip.forCoords("g6_mock_blip_style", vector.create(1, 2, 3))
	assert(b ~= nil and b:exists(), "blip")
	b:setPosition(vector.create(4, 5, 6))
	assert(b:position() == vector.create(4, 5, 6), "blip position")
	b:setSprite(0x1234)
	assert(b:addModifier("x"), "modifier")
	assert(not blip.new(99):exists(), "no blip 99")
	-- REMOVE_BLIP is 'J' (in/out int32): the id goes in through the pointer and the value read back comes out
	local bid = b.id
	assert(b:remove() == true and b.id == 0, "remove clears the id")
	assert(not blip.new(bid):exists(), "removed blip is gone")
	assert(b:remove() == false, "an id of 0 is not passed again")
	local gone = blip.new(99)
	assert(gone:remove() == false and gone.id == 99, "unknown id: left as it was")
	local left = names.map.removeBlip(-1)
	assert(left == -1, "J: a negative id round-trips through the 32-bit scratch")
	done = true
end)

script.register("race_test.done", function()
	while not done do
		script.wait(16)
	end
	script.log("info", "PASS race_test")
end)
