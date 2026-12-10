--!nonstrict
-- street_race: press E to start a two-lap race on a waypoint recording against three AI drivers (Luau twin of
-- sdk/examples/python/street_race.py; same behaviour and log lines, sdk/docs/race.md).
-- Shows @gta6/route, @gta6/race (pure progress), @gta6/ai, @gta6/blip, ui.objective and m.allowObserved (the mod
-- opts in to exactly the observed natives it calls, so it runs on a host without allow_unverified).
-- Mock-only values (nothing here has run in game, gap G-132): the recording g6_mock_race_loop, the registry ids
-- 0xA101..0xA103 / 0xA111..0xA113 and the blip style g6_mock_blip_style. In game there is no ped-spawn path yet, no
-- known race-loop recording and no known blip style; set ROUTE, RACERS and BLIP_STYLE first. Each race makes its
-- checkpoint blip and removes it (REMOVE_BLIP, in/out 'J') when the race ends or the mod stops.
-- Offline: g6_luau_runner sdk\luau\lib sdk\luau\examples\street_race\init.luau 40000 --press INPUT_CONTEXT@496
--          (add --strict-status to run as in game, on the mod's opt-in alone)

local game = require("@gta6/game")
local ui = require("@gta6/ui")
local race = require("@gta6/race")
local route, ai, blip = game.route, game.ai, game.blip

-- Config. GTA VI input action (sdk/docs/api/controls.md); Default pad buttons: sdk/docs/api/control_bindings.md (no keyboard defaults in this build).
local KEY_START = game.Control.CONTEXT -- D-pad right (PAD_LRIGHT) in all three layouts
local ROUTE = game.hashOf("g6_mock_race_loop") -- mock-only recording (a closed 300 m loop)
local RACERS = { { 0xA101, 0xA111, 20.0 }, { 0xA102, 0xA112, 22.0 }, { 0xA103, 0xA113, 25.0 } } -- mock-only, m/s
local BLIP_STYLE = game.hashOf("g6_mock_blip_style") -- mock-only: the game's blip styles were not read
local LAPS = 2
local CHECKPOINT_EVERY_M = 100.0
local GRID_GAP_M = 8.0 -- cars line up behind the start line, this far apart
local COUNTDOWN = { 3, 2, 1 }
local DNF_AFTER_MS = 3000 -- after the last AI driver finishes

-- Every observed native this mod calls (its explicit opt-in; the global allow_unverified policy is unchanged).
local NATIVES_USED = {
	route.NATIVES, ai.NATIVES, blip.NATIVES,
	{
		["ENTITY.FREEZE_ENTITY_POSITION"] = "7D9EFB7AD6B19754",
		["ENTITY.GET_ENTITY_COORDS_F44D"] = "A86D5F069399F44D",
		["ENTITY.SET_ENTITY_COORDS"] = "06843DA7060A026B",
		["PAD.IS_CONTROL_JUST_PRESSED"] = "580417101DDB492F",
		["PED.SET_PED_INTO_VEHICLE"] = "F75B0D629E1C063D",
		["PLAYER.PLAYER_PED_ID_0EE0"] = "096275889B8E0EE0",
		["UNKNOWN._GET_REGISTERED_PED"] = "4CF27CB4CA538E0D",
		["UNKNOWN._GET_REGISTERED_VEHICLE"] = "756CD37D14B03371",
		["UILOG._UILOG_SET_CACHED_OBJECTIVE"] = "0CB5D1E14473D8A5",
		["UILOG._UILOG_PRINT_CACHED_OBJECTIVE"] = "E9990552DEC71600",
		["UILOG._UILOG_CLEAR_CACHED_OBJECTIVE"] = "DFF0D417277B41F8",
	},
}

local m = game.mod("street_race")
m.allowObserved(NATIVES_USED)
local running = false
local checkpointBlip = nil -- this race's checkpoint blip; nil when there is none
local liveCars = {}
local liveRec = nil

local function ms(t: number): number
	return math.floor(t + 0.5)
end

local function positions(cars)
	local out = { you = game.player.ped():position() }
	for _, c in cars do
		out[c.name] = c.veh:position()
	end
	return out
end

local function stopCars(cars)
	for _, c in cars do
		ai.clearVehicleTasks(c.veh)
		c.veh:freeze(false)
	end
end

local function removeBlip()
	local b = checkpointBlip
	checkpointBlip = nil
	if b then
		b:remove()
	end
end

local function runRace(rec)
	if not rec:load(3000) then
		m.warn(string.format("route 0x%08x did not load", rec.hash))
		return
	end
	local track = race.Route.new(rec:points(), true)
	m.log(string.format("route %d points, %.0f m", rec:pointCount(), track.length))

	local cars = {}
	for k, r in RACERS do
		local ped, veh = game.registry.ped(r[1]), game.registry.vehicle(r[2])
		if ped == nil or veh == nil then
			m.warn(string.format("racer 0x%x / 0x%x not found", r[1], r[2]))
			continue
		end
		veh:setPosition(track:pointAt(track.length - GRID_GAP_M * k))
		ped:putInto(veh)
		veh:freeze(true)
		ai.racerSetup(ped)
		table.insert(cars, { name = "ai" .. k, ped = ped, veh = veh, speed = r[3] })
	end
	liveCars = cars

	local ids = { "you" }
	for _, c in cars do
		table.insert(ids, c.name)
	end
	local progress = race.RaceProgress.new(track, ids, { laps = LAPS, checkpointEveryM = CHECKPOINT_EVERY_M })
	local first = track:pointAt(progress.checkpoints[1])
	checkpointBlip = blip.forCoords(BLIP_STYLE, first) -- nil when the game made none

	for _, s in COUNTDOWN do
		ui.objective(tostring(s), 900)
		m.log(`countdown {s}`)
		game.wait(1000)
	end
	ui.objective("GO", 1000)
	for _, c in cars do
		c.veh:freeze(false)
		ai.followRecording(c.ped, c.veh, ROUTE, { startIndex = 0 })
		ai.overridePlaybackSpeed(c.veh, c.speed)
	end
	progress:start(game.now(), positions(cars))
	m.log("go")

	local byName = {}
	for _, c in cars do
		byName[c.name] = c
	end
	local lastAiFinish = nil
	while not progress:complete() do
		game.wait(0)
		for _, ev in progress:update(game.now(), positions(cars)) do
			local t = ms(ev.timeMs - progress.startMs)
			if ev.kind == "checkpoint" then
				m.log(string.format("%s checkpoint %d lap %d at %d ms", ev.racer, ev.checkpoint, ev.lap, t))
			elseif ev.kind == "lap" then
				m.log(string.format("%s lap %d in %d ms", ev.racer, ev.lap, ms(ev.lapMs)))
				local car = byName[ev.racer]
				if car ~= nil and ev.lap < LAPS then -- the recording ends at the line: drive it again
					ai.followRecording(car.ped, car.veh, ROUTE, { startIndex = 0 })
					ai.overridePlaybackSpeed(car.veh, car.speed)
				end
			elseif ev.kind == "finish" then
				m.log(string.format("%s finished %d at %d ms", ev.racer, ev.place, t))
				local car = byName[ev.racer]
				if car ~= nil then
					ai.clearVehicleTasks(car.veh)
					lastAiFinish = game.now()
				end
			else
				m.log(string.format("%s %s (%.1f m)", ev.racer, (string.gsub(ev.kind, "_", " ")), ev.offset))
			end
		end
		local nxt = progress:nextCheckpointPoint("you")
		if checkpointBlip and nxt ~= nil then
			checkpointBlip:setPosition(nxt)
		end
		local aiDone = true
		for _, c in cars do
			local st = progress.racers[c.name]
			if not (st.finished or st.dnf) then
				aiDone = false
			end
		end
		if aiDone and lastAiFinish ~= nil and game.now() - lastAiFinish >= DNF_AFTER_MS then
			for _, name in ids do
				local st = progress.racers[name]
				if not st.finished and not st.dnf then
					progress:dnf(name)
					m.log(`{name} did not finish`)
				end
			end
		end
	end
	m.log("standings: " .. table.concat(progress:standings(), ", "))
	ui.objective(string.format("Position %d / %d", progress:position("you"), #ids), 3000)
end

m.onKey(KEY_START, function()
	if running then
		m.log("a race is already running")
		return
	end
	running = true
	local rec = route.recording(ROUTE)
	liveRec = rec
	local ok, err = pcall(runRace, rec)
	stopCars(liveCars)
	liveCars = {}
	removeBlip()
	rec:remove()
	liveRec = nil
	running = false
	if not ok then
		error(err, 0)
	end
end)

m.onStop(function() -- a race cut short by the stop event: its handler never resumes
	stopCars(liveCars)
	removeBlip()
	if liveRec then
		liveRec:remove()
	end
end)
