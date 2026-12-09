--!nonstrict
-- @gta6/game: the script layer helpers (Luau twin of sdk/python/gta6mod/game). Design: sdk/docs/script_layer.md.
--
--   local game = require("@gta6/game")
--   local m = game.mod("god_mode")
--   local god = m.toggle(game.Control.DETONATE)
--   god.onEnable(function() game.player.ped():setInvincible(true) end)
--   m.every(250, function() ... end, god)
--   local menu = m.menu("Trainer")   -- a game-drawn menu (@gta6/menu): menu.begin() ... menu.endMenu() in m.loop
--
-- Helpers call natives through @gta6/names only, so status checks and marshalling are the raw
-- wrappers' own. Helpers that wait (models.request, Vehicle.spawn, world.findGround) block the calling
-- script with script.wait; call them from a script, not from top-level mod code.

local script = require("@gta6/script")
local native = require("@gta6/native")
local names = require("@gta6/names")
local controlsData = require("@gta6/controls")
local hotkeysLib = require("@gta6/hotkeys")
local actionsLib = require("@gta6/actions")
local input = require("@gta6/input")
local vehicleLib = require("@gta6/vehicle")
local drivetrainLib = require("@gta6/drivetrain")
local menuLib = require("@gta6/menu")
local routeLib = require("@gta6/route")
local aiLib = require("@gta6/ai")
local blipLib = require("@gta6/blip")

local game = {}
game.names = names
game.route = routeLib -- waypoint recordings, AI drive tasks, map blips (sdk/docs/race.md)
game.ai = aiLib
game.blip = blipLib

-- ------------------------------------------------------------------ core
function game.wait(ms: number?)
	script.wait(ms or 0)
end

function game.now(): number
	return script.now()
end

-- level: "debug" | "info" | "warn" | "error" (case-insensitive); source: log source, default the running script
function game.log(msg: string, level: string?, source: string?)
	script.log(string.lower(level or "info"), tostring(msg), source)
end

function game.joaat(s: string): number
	return native.joaat(s)
end

-- A 32-bit Hash argument from a name or a number: a string is hashed like GET_HASH_KEY (joaat, ASCII lower-cased
-- first), a number is taken as the hash itself (mod 2^32). Helpers use it for the parameters re-db types Hash from
-- handler or script evidence (findings/phase5/34, 36, 38). Pass the number when a key is case-sensitive or not a name.
function game.hashOf(value: string | number): number
	if typeof(value) == "string" then
		return native.joaat(value)
	elseif typeof(value) == "number" then
		return value % 4294967296
	end
	error("expected a name (string) or a hash (number), got " .. typeof(value), 2)
end

-- ------------------------------------------------------------------ entities
-- A wrapper holds the 16-byte handle buffer exactly as a native returned it. It never builds or
-- changes a handle. A handle whose low 8 bytes are 0 means "no entity" (isValid() is false).

--- Driver seat for SET_PED_INTO_VEHICLE. Static evidence (findings/phase5/30_script_layer_evidence.md, G-083):
--- the handler maps seat s >= -1 to internal seat s + 1 (-2 = any free seat), and story scripts pass -1 at 197
--- of the 203 sites that seat the player ped. Not yet confirmed in game.
game.SEAT_DRIVER = -1

local Entity = {}
Entity.__index = Entity
local Ped = setmetatable({}, { __index = Entity })
Ped.__index = Ped
local Vehicle = setmetatable({}, { __index = Entity })
Vehicle.__index = Vehicle

function Entity.new(handle)
	return setmetatable({ handle = handle }, Entity)
end
function Ped.new(handle)
	return setmetatable({ handle = handle }, Ped)
end
function Vehicle.new(handle)
	return setmetatable({ handle = handle }, Vehicle)
end

local function handleIsValid(h): boolean
	if typeof(h) == "buffer" then
		return buffer.len(h) == 16 and (buffer.readu32(h, 0) ~= 0 or buffer.readu32(h, 4) ~= 0)
	elseif typeof(h) == "number" then
		return h ~= 0
	end
	return false
end

local function handlesEqual(a, b): boolean
	if typeof(a) == "buffer" and typeof(b) == "buffer" then
		if buffer.len(a) ~= buffer.len(b) then
			return false
		end
		for off = 0, buffer.len(a) - 4, 4 do
			if buffer.readu32(a, off) ~= buffer.readu32(b, off) then
				return false
			end
		end
		return true
	end
	return a == b
end

function Entity:isValid(): boolean
	return handleIsValid(self.handle)
end
function Entity:equals(other): boolean
	return other ~= nil and handlesEqual(self.handle, other.handle)
end
function Entity:exists(): boolean
	return self:isValid() and names.entity.doesExist(self.handle)
end
function Entity:position(): vector
	return names.entity.getCoords(self.handle, true, false)
end
function Entity:setPosition(v: vector)
	names.entity.setCoords(self.handle, v, false, false, false, false)
end
function Entity:heading(): number
	return names.entity.getHeading(self.handle)
end
function Entity:setHeading(degrees: number)
	names.entity.setHeading(self.handle, degrees)
end
function Entity:health(): number
	return names.entity.getHealth(self.handle)
end
function Entity:setHealth(value: number)
	names.entity.setHealth(self.handle, value, 0, 0, 0) -- killer: no entity
end
function Entity:maxHealth(): number
	return names.entity.getMaxHealth(self.handle, false)
end
function Entity:heal()
	self:setHealth(self:maxHealth())
end
function Entity:isDead(): boolean
	return names.entity.isDead(self.handle)
end
function Entity:speed(): number
	return names.entity.getSpeed(self.handle)
end
function Entity:forward(): vector
	return names.entity.getForwardVector(self.handle)
end
-- GET_ENTITY_MODEL: the 64-bit model key as "0x" and 16 hex digits (G-131); compare it with models.hashOf(name).
function Entity:model(): string
	return names.entity.getModel(self.handle)
end
function Entity:isVisible(): boolean
	return names.entity.isVisible(self.handle)
end
function Entity:setVisible(on: boolean)
	names.entity.setVisible(self.handle, on)
end
function Entity:setInvincible(on: boolean?)
	names.entity.setInvincible(self.handle, on ~= false)
end
function Entity:freeze(on: boolean?)
	names.entity.freezePosition(self.handle, on ~= false)
end
function Entity:setVelocity(v: vector)
	names.entity.setVelocity(self.handle, v)
end
-- World position of a point in this entity's local frame (x right, y forward, z up).
function Entity:offset(x: number?, y: number?, z: number?): vector
	return names.entity.getOffsetFromEntityInWorldCoords(self.handle, vector.create(x or 0, y or 0, z or 0))
end
function Entity:distanceTo(other): number
	local b = if type(other) == "vector" then other else other:position()
	return vector.magnitude(self:position() - b)
end

function Ped:setCanRagdoll(on: boolean)
	names.ped.setCanRagdoll(self.handle, on)
end
function Ped:inVehicle(): boolean
	return names.ped.isInAnyVehicle(self.handle, false, 0, 0)
end
-- The vehicle this ped is in, or nil.
function Ped:vehicle()
	if not self:inVehicle() then
		return nil
	end
	local v = Vehicle.new(names.ped.getVehiclePedIsUsing(self.handle, 0))
	return if v:isValid() then v else nil
end
function Ped:putInto(vehicle, seat: number?)
	names.ped.setIntoVehicle(self.handle, vehicle.handle, seat or game.SEAT_DRIVER)
end
-- _SET_PED_BLACKBOARD_HASH: set the ped blackboard variable `variable` to the hash `value` (each a name or a
-- number, see game.hashOf). removeTimer is passed unchanged; its unit and special values are not established.
-- Evidence: same handler code as _SET_PED_BLACKBOARD_INT (core 0x144be2090, key tagged with bit 33);
-- variableName compare-proven (findings/phase5/34), value a hash by script evidence (findings/phase5/38 §2.2).
-- No getter: whether _GET_PED_BLACKBOARD_HASH reads this back is not established (findings/phase5/36 §3).
-- Unverified live.
function Ped:setBlackboardHash(variable: string | number, value: string | number, removeTimer: number)
	names.ped.setBlackboardHash(self.handle, game.hashOf(variable), game.hashOf(value), removeTimer)
end
-- TASK_REACT: give this ped the react task toward reactingTo (an entity, or nil for a null handle) at coords, with
-- the reaction `reaction` (a name or a number). Evidence: the handler builds a task (vtable 0x1464089a0) and copies
-- the reaction key into it (findings/phase5/36 §3); the key is a hash by script evidence, shared with TASK_COWER
-- and the emotional-preset natives (findings/phase5/38 §2.2). p6, p7 (floats) and p8 (int) are passed unchanged;
-- their meaning, and the reactions the game accepts, are unknown. Unverified live.
function Ped:taskReact(reactingTo, coords: vector, reaction: string | number, p6: number, p7: number, p8: number)
	local target = if reactingTo ~= nil then reactingTo.handle else 0
	names.task.react(self.handle, target, coords, game.hashOf(reaction), p6, p7, p8)
end

function Vehicle:repair()
	names.vehicle.setFixed(self.handle)
end

-- Delete the entity (DELETE_ENTITY). The native takes the handle by pointer and clears it, so the wrapper's
-- handle becomes what the game wrote back: an all-zero handle (isValid() false) once it is gone. The game only
-- deletes entities this script created; it clears the handle either way.
function Entity:delete()
	self.handle = names.entity.delete(self.handle)
end
-- Tell the game this script no longer needs the entity (SET_ENTITY_AS_NO_LONGER_NEEDED); the world may clean
-- it up later. The game clears the handle (isValid() false) only when it accepted the release.
function Entity:release()
	self.handle = names.entity.setAsNoLongerNeeded(self.handle)
end
-- DECOR_SET_STRING: store the 32-bit `value` under the decorator `name` on this entity (each a name or a number,
-- see game.hashOf); returns the native's BOOL. propertyName is compare-proven (findings/phase5/34); value is a hash
-- by script evidence, stored at decorator entry +0x18 only after the handler checks that entry's type is 4
-- (findings/phase5/38 §2.2). Which game.decor.register type makes it so is not established. Unverified live.
function Entity:decorSetString(name: string | number, value: string | number): boolean
	return names.decorator.decorSetString(self.handle, game.hashOf(name), game.hashOf(value))
end

game.Entity = Entity
game.Ped = Ped
game.Vehicle = Vehicle

-- ------------------------------------------------------------------ decorators
local decor = {}
-- DECOR_REGISTER: register the decorator `name` (a name or a number) with the int decorType, passed unchanged.
-- propertyName is compare-proven (a hash map keyed by it, findings/phase5/34); what the type values mean in GTA VI
-- is not established (DECOR_SET_STRING stores only into an entry of type 4). Unverified live.
function decor.register(name: string | number, decorType: number)
	names.decorator.decorRegister(game.hashOf(name), decorType)
end
game.decor = decor

-- ------------------------------------------------------------------ script entity registry
-- The GTA VI way story scripts get their peds, vehicles, props, pickups, trains, volumes and scenario points
-- (findings/phase5/32, G-030; the _GET_REGISTERED_* natives, named at high confidence from their handler chains):
-- a 32-bit id is resolved in the running script's scope, and a typed builder returns the member's 16-byte handle
-- only when its type tag matches (joaat of ped, vehicle, prop, pickup, weaponpickup, train); otherwise a null
-- handle, which these helpers return as nil. What the id is, is not established, so it is a number only (a string
-- is refused, not hashed into a guess). Observed natives, unverified live.
local registry = {}

local function registryId(id: number): number
	if typeof(id) ~= "number" then
		error("registry id must be a number, got " .. typeof(id), 3)
	end
	return id % 4294967296
end

local function nonNull(h): any
	return if handleIsValid(h) then h else nil
end

-- _GET_REGISTERED_PED: a member tagged ped, or the ped of a member tagged perschar.
function registry.ped(id: number)
	local p = Ped.new(names.unknown.getRegisteredPed(registryId(id)))
	return if p:isValid() then p else nil
end
-- _GET_REGISTERED_VEHICLE: a member tagged vehicle.
function registry.vehicle(id: number)
	local v = Vehicle.new(names.unknown.getRegisteredVehicle(registryId(id)))
	return if v:isValid() then v else nil
end
-- _GET_REGISTERED_TRAIN: a member tagged train (its results go to Vehicle parameters).
function registry.train(id: number)
	local v = Vehicle.new(names.unknown.getRegisteredTrain(registryId(id)))
	return if v:isValid() then v else nil
end
-- _GET_REGISTERED_PROP: a member tagged prop.
function registry.prop(id: number)
	local e = Entity.new(names.unknown.getRegisteredProp(registryId(id)))
	return if e:isValid() then e else nil
end
-- _GET_REGISTERED_PICKUP: a member tagged pickup.
function registry.pickup(id: number)
	local e = Entity.new(names.unknown.getRegisteredPickup(registryId(id)))
	return if e:isValid() then e else nil
end
-- _GET_REGISTERED_WEAPON_PICKUP: a member tagged weaponpickup.
function registry.weaponPickup(id: number)
	local e = Entity.new(names.unknown.getRegisteredWeaponPickup(registryId(id)))
	return if e:isValid() then e else nil
end
-- _GET_REGISTERED_PERSCHAR_PED: the ped handle of the member's perschar store entry (+0x18).
function registry.perscharPed(id: number)
	local p = Ped.new(names.unknown.getRegisteredPerscharPed(registryId(id)))
	return if p:isValid() then p else nil
end
-- _GET_REGISTERED_PERSCHAR: the persistent-character handle (+0x8 of the perschar store entry) as the 16-byte
-- buffer the native returned (a PersChar is not an entity, so no wrapper), or nil.
function registry.perschar(id: number): buffer?
	return nonNull(names.unknown.getRegisteredPerschar(registryId(id)))
end
-- _GET_REGISTERED_VOLUME: the 32-bit volume handle (+0x4 of the volume store entry), or nil when the game returns
-- -1 (the store's value for no volume).
function registry.volume(id: number): number?
	local v = names.unknown.getRegisteredVolume(registryId(id))
	return if v == -1 then nil else v
end
-- _GET_REGISTERED_SCENARIO_POINT: the member's 16-byte scenario-point handle (the 'h' code, G-099) as a buffer to
-- pass to scenario-point natives, or nil when it is null.
function registry.scenarioPoint(id: number): buffer?
	return nonNull(names.unknown.getRegisteredScenarioPoint(registryId(id)))
end
game.registry = registry

-- ------------------------------------------------------------------ 2D drawing
-- The script draw builder 0x143c34710 (findings/phase5/34, "the script 2D draw builder"); both natives are named
-- at MEDIUM confidence and unverified live. Observed: a centre x/y, width and height (stored as x +- w/2,
-- y +- h/2), a float at item +0x1c, four ints clamped to 0..255 packed into one colour word, two UV pairs; items
-- come from a per-frame buffer, so draw again every tick [inferred]. Not established: the coordinate units (GTA V:
-- 0..1 of the screen), what the +0x1c float does (nativedb's name "heading"), and the colour order (nativedb:
-- red, green, blue, alpha). color = { r, g, b, a? } (0..255, alpha default 255). Call from a script tick, never
-- from an @gta6/ui frame function.
local draw = {}

local function rgba(color: { number }): (number, number, number, number)
	local n = #color
	if n ~= 3 and n ~= 4 then
		error("color must be { r, g, b } or { r, g, b, a }, got " .. n .. " values", 3)
	end
	return color[1], color[2], color[3], if n == 4 then color[4] else 255
end

-- _DRAW_RECT (medium): a filled rectangle centred on (x, y), units 0..1 of the screen. For boxes, text, images and
-- menus on a 1920 x 1080 canvas use @gta6/draw and @gta6/menu instead (sdk/docs/draw.md). heading: rotation in
-- radians (the renderer feeds it to cosf/sinf), default 0. p0: the native's first int; 0..7 picks an entry of the
-- 8-entry table 0x14ab42e40, and a non-zero entry draws a game texture by id instead of a flat colour, so the
-- default is -1 (always a plain rectangle; findings/phase5/41_native_draw.md).
function draw.rect(x: number, y: number, width: number, height: number, color: { number }, heading: number?, p0: number?)
	local r, g, b, a = rgba(color)
	names.unknown.drawRect(p0 or -1, x, y, width, height, heading or 0, r, g, b, a)
end
-- _DRAW_SPRITE_WITH_UV (medium): a textured rectangle centred on (x, y) with uv = { u1, v1, u2, v2 }.
-- textureDictRaw / textureNameRaw: the native's two 64-bit arguments, passed unchanged (a Luau number holds 53
-- bits); they go to the texture lookup 0x1444fb010, and whether they are script string objects or 64-bit keys is
-- not established, so the SDK cannot build them from a name yet. color and heading as for draw.rect.
function draw.spriteWithUv(textureDictRaw: number, textureNameRaw: number, x: number, y: number, width: number,
	height: number, color: { number }, uv: { number }, heading: number?)
	local r, g, b, a = rgba(color)
	if #uv ~= 4 then
		error("uv must be { u1, v1, u2, v2 }, got " .. #uv .. " values", 2)
	end
	names.graphics.drawSpriteWithUv(textureDictRaw, textureNameRaw, x, y, width, height, heading or 0, r, g, b, a,
		uv[1], uv[2], uv[3], uv[4])
end
game.draw = draw

-- ------------------------------------------------------------------ models
-- A model is a name or its 64-bit GTA VI model key (G-131): the MurmurHash3 h1 of the lower-cased name, not GTA V's
-- 32-bit joaat. A Luau number cannot hold 64 bits, so a key is the string "0x" and 16 hex digits (what
-- native.modelKey and GET_ENTITY_MODEL return; == compares two keys). REQUEST_MODEL, HAS_MODEL_LOADED,
-- IS_MODEL_VALID and SET_MODEL_AS_NO_LONGER_NEEDED take it as such (signature code 'm').
local models = {}

-- The key of a name, or a key ("0x" and 16 hex digits, or an integer <= 2^53) in the canonical string form.
function models.hashOf(model: string | number): string
	return native.modelKey(model)
end
models.key = models.hashOf
function models.isValid(model: string | number): boolean
	return names.streaming.isModelValid(models.hashOf(model))
end
-- Models each script thread has requested and is still waiting for. A mod's stop() releases the ones
-- held by its cancelled scripts (Python gets the same from the generator's finally block).
local pendingModels: { [thread]: { [string]: boolean } } = setmetatable({}, { __mode = "k" }) :: any

-- Request a model and wait (blocking this script) until it is loaded. False on timeout (the request is
-- released again).
function models.request(model: string | number, timeoutMs: number?): boolean
	local h = models.hashOf(model)
	names.streaming.requestModel(h, false)
	local co = coroutine.running()
	local mine = pendingModels[co] or {}
	pendingModels[co] = mine
	mine[h] = true
	local deadline = script.now() + (timeoutMs or 2000)
	while not names.streaming.hasModelLoaded(h) do
		if script.now() > deadline then
			mine[h] = nil
			models.release(h)
			return false
		end
		script.wait(0)
	end
	mine[h] = nil
	return true
end
function models.release(model: string | number)
	names.streaming.setModelAsNoLongerNeeded(models.hashOf(model))
end
game.models = models

local function releasePendingModels(co: thread)
	local mine = pendingModels[co]
	if mine then
		pendingModels[co] = nil
		for h in mine do
			models.release(h)
		end
	end
end

-- Stream the model, create the vehicle, release the model (blocks this script). Nil when the model does
-- not load in time or the game refuses to create the vehicle.
function Vehicle.spawn(model: string | number, pos: vector, heading: number?, timeoutMs: number?)
	local h = models.hashOf(model)
	if not models.request(h, timeoutMs or 2000) then
		return nil
	end
	-- CREATE_VEHICLE is still the GTA V seed hash (no 1.0.2.1 handler; the game's creator A721084C169B6AD6 is
	-- Task-based and not wrapped, G-082). Its seed slot is a 32-bit Hash: the key's low 32 bits (last 8 hex digits).
	local low32 = tonumber(string.sub(h, 11), 16) :: number
	local veh = Vehicle.new(names.vehicle.create(low32, pos.x, pos.y, pos.z, heading or 0, false, false, false))
	models.release(h)
	return if veh:isValid() then veh else nil
end

-- ------------------------------------------------------------------ player
local player = {}

function player.ped()
	return Ped.new(names.player.pedId())
end
-- Player index: GET_PLAYER_INDEX (observed handler 0x144501320), which takes the PLAYER_ID role in GTA VI
-- scripts: it returns 0, and its result is what scripts pass in 1-slot player-index arguments
-- (findings/phase5/30_script_layer_evidence.md, G-082).
function player.id(): number
	return names.player.getIndex()
end
function player.position(): vector
	return player.ped():position()
end
function player.vehicle()
	return player.ped():vehicle()
end
-- Move the player, or the vehicle the player is in when withVehicle is not false.
function player.teleport(pos: vector, heading: number?, withVehicle: boolean?)
	local ped = player.ped()
	local target = (withVehicle ~= false and ped:vehicle()) or ped
	target:setPosition(pos)
	if heading ~= nil then
		target:setHeading(heading)
	end
end
-- GET/CLEAR_PLAYER_WANTED_LEVEL take the player *ped*, not the player index: the handlers pass both argument
-- slots as one 16-byte handle to the ped resolver 0x14526e340, and a non-ped argument resolves to null, so the
-- level reads 0 and nothing is cleared (re-db script-vm.param_types.json, G-090).
function player.wantedLevel(): number
	return names.player.getWantedLevel(player.ped().handle)
end
function player.clearWanted()
	names.player.clearWantedLevel(player.ped().handle)
end
-- SET_PLAYER_WANTED_LEVEL (medium, findings/phase5/32): request wanted level `level` for the player ped (same ped
-- resolver as GET/CLEAR, G-090; then player.wanted.request_level 0x142367480 with three fixed flags of unknown
-- meaning; level 0 takes the clear path). Whether it applies in the same frame, and whether the max wanted level
-- caps it, is not established. Unverified live.
function player.setWanted(level: number)
	names.player.setWantedLevel(player.ped().handle, level)
end
function player.maxWanted(): number
	return names.player.getMaxWantedLevel()
end
function player.setMaxWanted(level: number)
	names.player.setMaxWantedLevel(level)
end
game.player = player

-- ------------------------------------------------------------------ world
local world = {}

-- The map waypoint, or nil when none is set. Its z may be 0; probe the ground before using it.
function world.waypoint(): vector?
	if not names.map.isWaypointActive() then
		return nil
	end
	return names.map.getWaypointCoords()
end
function world.requestCollision(pos: vector)
	names.streaming.requestCollisionAtCoord(pos)
end
-- One ground probe straight down from probeZ. Nil when there is no loaded ground there.
function world.groundZ(x: number, y: number, probeZ: number?): number?
	local found, z = names.misc.getGroundZAndNormalFor3dCoord(vector.create(x, y, probeZ or 1000))
	return if found then z else nil
end
-- Request collision at (x, y) and probe until ground is found (blocks this script). Nil on timeout.
function world.findGround(x: number, y: number, timeoutMs: number?, probeZ: number?): number?
	local pz = probeZ or 1000
	local deadline = script.now() + (timeoutMs or 1500)
	while true do
		world.requestCollision(vector.create(x, y, pz))
		local z = world.groundZ(x, y, pz)
		if z ~= nil or script.now() > deadline then
			return z
		end
		script.wait(0)
	end
end
function world.setTimeScale(scale: number)
	names.misc.setTimeScale(scale)
end
-- ADD_RELATIONSHIP_GROUP (medium, findings/phase5/32): find or create the relationship group `name` (a name or a
-- number; GTA VI passes a 32-bit hash where GTA V took a string) and return the group hash the handler writes back,
-- or nil when it returns false (it does for name 0). The group is a script resource of the calling script's thread.
-- Unverified live.
function world.addRelationshipGroup(name: string | number): number?
	local ok, group = names.ped.addRelationshipGroup(game.hashOf(name))
	return if ok then group % 4294967296 else nil
end
-- REMOVE_RELATIONSHIP_GROUP: release a group made by addRelationshipGroup (same group table and script resource
-- type, findings/phase5/32). Unverified live.
function world.removeRelationshipGroup(group: string | number)
	names.ped.removeRelationshipGroup(game.hashOf(group))
end
game.world = world

-- ------------------------------------------------------------------ clock
local clock = {}

function clock.time(): (number, number, number)
	return names.clock.getHours(), names.clock.getMinutes(), names.clock.getSeconds()
end
function clock.setTime(hours: number, minutes: number?, seconds: number?)
	names.clock.setTime(hours, minutes or 0, seconds or 0, 0)
end
function clock.add(hours: number?, minutes: number?, seconds: number?)
	names.clock.addToClockTime(hours or 0, minutes or 0, seconds or 0)
end
function clock.pause(on: boolean?)
	names.clock.pause(on ~= false, 0)
end
game.clock = clock

-- ------------------------------------------------------------------ controls
-- Input actions (script keys) and control groups of this build, from @gta6/controls (generated;
-- sdk/docs/api/controls.md). An action may also be given as an "INPUT_*" string or a number.
game.Control = controlsData.Control
game.ControlGroup = controlsData.ControlGroup

-- pad: control group, default ControlGroup.PLAYER_CONTROL (0)
local controls = {}
function controls.justPressed(action: number | string, pad: number?): boolean
	return names.pad.isControlJustPressed(pad or 0, action)
end
function controls.pressed(action: number | string, pad: number?): boolean
	return names.pad.isControlPressed(pad or 0, action)
end
function controls.justReleased(action: number | string, pad: number?): boolean
	return names.pad.isControlJustReleased(pad or 0, action)
end
function controls.released(action: number | string, pad: number?): boolean
	return names.pad.isControlReleased(pad or 0, action)
end
-- Analogue value of the action (axis or trigger), as GET_CONTROL_NORMAL returns it.
function controls.normal(action: number | string, pad: number?): number
	return names.pad.getControlNormal(pad or 0, action)
end
-- Disable an action for this frame (call every tick to keep it disabled).
function controls.disable(action: number | string, pad: number?)
	names.pad.disableControlAction(pad or 0, action, false)
end
function controls.enable(action: number | string, pad: number?)
	names.pad.enableControlAction(pad or 0, action, false)
end
game.controls = controls

-- ------------------------------------------------------------------ mod input (sdk/docs/input.md)
-- Host pads and keys as named mod actions, through the runtime's input layer (@gta6/input). Bindings are text:
-- game.Pad.RB is "PAD_RB", game.Key.PGUP is "KEY_PGUP"; game.chord(Pad.LB, Pad.A) is "PAD_LB+PAD_A" (modifiers
-- first); game.threshold(Pad.LT, 0.3) is "PAD_LT>0.30". Defaults a mod picks are its own choice, not the game's.
local Pad = table.freeze({
	A = "PAD_A", B = "PAD_B", X = "PAD_X", Y = "PAD_Y", LB = "PAD_LB", RB = "PAD_RB", LS = "PAD_LS", RS = "PAD_RS",
	START = "PAD_START", BACK = "PAD_BACK", UP = "PAD_UP", DOWN = "PAD_DOWN", LEFT = "PAD_LEFT", RIGHT = "PAD_RIGHT",
	LT = "PAD_LT", RT = "PAD_RT", LS_UP = "PAD_LS_UP", LS_DOWN = "PAD_LS_DOWN", LS_LEFT = "PAD_LS_LEFT",
	LS_RIGHT = "PAD_LS_RIGHT", RS_UP = "PAD_RS_UP", RS_DOWN = "PAD_RS_DOWN", RS_LEFT = "PAD_RS_LEFT",
	RS_RIGHT = "PAD_RS_RIGHT",
})
-- The G6_PAD_* bits of g6_pad_state.buttons (XInput's values), for input.pad() and m.inject.
local PadBit = table.freeze({
	UP = 0x0001, DOWN = 0x0002, LEFT = 0x0004, RIGHT = 0x0008, START = 0x0010, BACK = 0x0020, LS = 0x0040,
	RS = 0x0080, LB = 0x0100, RB = 0x0200, A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000,
})
local Key = setmetatable({}, {
	__index = function(_, k: string): string
		return "KEY_" .. k
	end,
})
game.Pad = Pad
game.PadBit = PadBit
game.Key = Key
game.input = input

function game.chord(...: string): string
	return table.concat({ ... }, "+")
end

function game.threshold(axis: string, value: number): string
	return string.format("%s>%.2f", axis, value)
end

-- A bindings value of m.action: nil, a token, or a list of tokens -> a list of tokens.
local function tokenList(v: any): { string }
	if v == nil then
		return {}
	elseif type(v) == "string" then
		return { v }
	end
	return v :: { string }
end

-- ------------------------------------------------------------------ vehicle state and drivetrain (sdk/docs/vehicle.md)
-- game.vehicle is @gta6/vehicle (seat, in play, vehicle id: memory reads, no natives) and game.drivetrain is
-- @gta6/drivetrain (reads, one-shot targets). A hold keeps targets for you: each setter takes effect now and is
-- refreshed every tick (script "gta6.drivetrain") until h:release(). It follows the vehicle the player drove when its
-- first target was accepted: in another vehicle or on foot every held target is dropped (h.lost says why); paused or
-- briefly a passenger of the same car, the targets stay held and the refresh is refused (the runtime lets them lapse).
--   local dt = m.drivetrain()          -- released by m.stop(); game.player.drivetrain() and Vehicle:drivetrain() by
--   dt:setGear(2); dt:setClutch(0)     -- h:release() or the host's stop event
--   local r = dt:read()                -- nil on foot, as a passenger, in an aircraft, paused or unavailable
game.vehicle = vehicleLib
game.drivetrain = drivetrainLib
game.Seat = table.freeze({ NONE = "none", DRIVER = "driver", AIRCRAFT_PILOT = "aircraft_pilot", PASSENGER = "passenger" })

local DT_BIT = table.freeze({ gear = 1, clutch = 2, throttle = 4, limiter = 8, reverseClamp = 16, engine = 32, shiftTime = 64 })
local DT_ALL = 127

local Hold = {}
Hold.__index = Hold
local liveHolds: { any } = {}
local vehicleHolds: { any } = {}   -- Vehicle:drivetrain(): one hold per handle
local playerHold: any = nil
local refreshing = false

local function newHold(handle: any, lapseMs: number?)
	return setmetatable({
		handle = handle,
		lapseMs = lapseMs or 0,
		bits = 0,
		spec = {
			gear = 0, clutch = 1, throttleMode = 0, throttleValue = 0, throttleMin = -1, throttleMax = 1, reverseClamp = 0,
			limiterRadS = 0, limiterBandRadS = 0, engineMode = 0, engineRadS = 0, engineMatchGear = 0, engineOffsetRadS = 0,
			shiftTimeS = 0,
		},
		vehicleId = 0,
		lastStatus = "ok",
		lost = "",
	}, Hold)
end

local function forgetHold(h)
	local i = table.find(liveHolds, h)
	if i then
		table.remove(liveHolds, i)
	end
end

-- The player drives the vehicle this hold is for (a handle hold checks it with a native, on the script thread).
function Hold._mine(self): boolean
	if self.handle == nil then
		return true
	end
	local v = player.vehicle()
	return v ~= nil and handlesEqual(v.handle, self.handle)
end

function Hold._drop(self, why: string)
	self.bits = 0
	self.vehicleId = 0
	self.lost = why
	forgetHold(self)
end

function Hold._push(self): boolean
	if self.bits == 0 then
		return true
	end
	local vid = vehicleLib.playerVehicleId()
	if self.vehicleId ~= 0 and vid ~= self.vehicleId then
		self:_drop(if vid == 0 then "the player left the vehicle" else "the player is in another vehicle")
		return false
	end
	if not self:_mine() then
		self.lastStatus = "invalid argument"
		return false
	end
	local spec = table.clone(self.spec)
	spec.set = self.bits
	spec.clear = 0
	spec.lapseMs = self.lapseMs
	local ok, st = drivetrainLib.send(spec)
	self.lastStatus = st
	if ok and self.vehicleId == 0 then
		self.vehicleId = vid
	end
	return ok
end

local function ensureRefresh()
	if refreshing then
		return
	end
	refreshing = true
	script.register("gta6.drivetrain", function()
		while true do
			for _, h in table.clone(liveHolds) do
				h:_push()
			end
			script.wait(0)
		end
	end)
end

function Hold._hold(self, bit: number, values: { [string]: any }): boolean
	for k, v in values do
		self.spec[k] = v
	end
	self.bits = bit32.bor(self.bits, bit)
	self.lost = ""
	if not table.find(liveHolds, self) then
		table.insert(liveHolds, self)
	end
	ensureRefresh()
	return self:_push()
end

function Hold.setGear(self, gear: number): boolean
	return self:_hold(DT_BIT.gear, { gear = gear })
end
function Hold.setClutch(self, engagement: number): boolean
	return self:_hold(DT_BIT.clutch, { clutch = engagement })
end
function Hold.setThrottle(self, value: number): boolean
	return self:_hold(DT_BIT.throttle, { throttleMode = 0, throttleValue = value, throttleMin = -1, throttleMax = 1 })
end
function Hold.scaleThrottle(self, scale: number, lo: number?, hi: number?): boolean
	return self:_hold(DT_BIT.throttle, { throttleMode = 1, throttleValue = scale, throttleMin = lo or -1, throttleMax = hi or 1 })
end
function Hold.setLimiter(self, limitRadS: number, bandRadS: number?): boolean
	return self:_hold(DT_BIT.limiter, { limiterRadS = limitRadS, limiterBandRadS = bandRadS or 0 })
end
function Hold.setLimiterRpm(self, limitRpm: number, bandRpm: number?): boolean
	return self:setLimiter(limitRpm / drivetrainLib.RAD_TO_RPM, (bandRpm or 0) / drivetrainLib.RAD_TO_RPM)
end
-- mode: "forward" (default; negative throttle -> 0 outside reverse), "all" or "off"
function Hold.clampReverse(self, mode: string?): boolean
	local m = mode or "forward"
	local v = if m == "forward" then 1 elseif m == "all" then 2 elseif m == "off" then 0 else error("clampReverse: \"forward\", \"all\" or \"off\"")
	return self:_hold(DT_BIT.reverseClamp, { reverseClamp = v })
end
function Hold.setEngine(self, radS: number): boolean
	return self:_hold(DT_BIT.engine, { engineMode = 0, engineRadS = radS })
end
function Hold.setEngineRpm(self, rpm: number): boolean
	return self:setEngine(rpm / drivetrainLib.RAD_TO_RPM)
end
function Hold.matchGear(self, gear: number, offsetRadS: number?): boolean
	return self:_hold(DT_BIT.engine, { engineMode = 1, engineMatchGear = gear, engineOffsetRadS = offsetRadS or 0 })
end
function Hold.setShiftTime(self, seconds: number): boolean
	return self:_hold(DT_BIT.shiftTime, { shiftTimeS = seconds })
end
-- Stop holding these targets ("gear", "clutch", "throttle", "limiter", "reverseClamp", "engine", "shiftTime"; none =
-- every target) and drop them in the runtime now.
function Hold.release(self, ...: string)
	local kinds = { ... }
	local bits = if #kinds == 0 then DT_ALL else 0
	for _, k in kinds do
		bits = bit32.bor(bits, DT_BIT[k] or error("release: unknown target " .. tostring(k)))
	end
	local dropped = bit32.band(self.bits, bits)
	self.bits = bit32.band(self.bits, bit32.bnot(bits))
	if dropped ~= 0 and self.vehicleId ~= 0 and self:_mine() then
		local _, st = drivetrainLib.send({ clear = dropped })
		self.lastStatus = st
	end
	if self.bits == 0 then
		self.vehicleId = 0
		forgetHold(self)
	end
end
function Hold.read(self)
	if not self:_mine() then
		return nil
	end
	local r, st = drivetrainLib.read()
	self.lastStatus = st
	return r
end
function Hold.status(_self)
	return drivetrainLib.status()
end
function Hold.held(self): { string }
	local out = {}
	for _, k in { "gear", "clutch", "throttle", "limiter", "reverseClamp", "engine", "shiftTime" } do
		if bit32.band(self.bits, DT_BIT[k]) ~= 0 then
			table.insert(out, k)
		end
	end
	return out
end
function Hold.active(self): boolean
	return self.bits ~= 0
end

-- Seat, vehicle id, in play, aircraft, cinematic camera in one pass (@gta6/vehicle read()).
function player.vehicleState()
	return vehicleLib.read()
end
-- The hold on the drivetrain of the vehicle the player drives (one per host; released by release() or the host stop).
function player.drivetrain()
	if playerHold == nil then
		playerHold = newHold(nil)
	end
	return playerHold
end
-- The hold on this vehicle's drivetrain (the same one on every call): reads and targets apply only while the player
-- drives this vehicle.
function Vehicle:drivetrain()
	for _, e in vehicleHolds do
		if handlesEqual(e.handle, self.handle) then
			return e.hold
		end
	end
	local h = newHold(self.handle)
	table.insert(vehicleHolds, { handle = self.handle, hold = h })
	return h
end

-- Rumble the pad: SET_CONTROL_SHAKE(pad, durationMs, frequency), frequency = strength 0..1 scaled to 0..255 (rounded).
-- The native is observed by hash (48B3886C1358D0D5); its argument meanings are GTA V's. Unverified live.
function game.vibrate(durationMs: number, strength: number?, pad: number?)
	local st = strength or 1
	if st ~= st then
		st = 0
	end
	st = math.clamp(st, 0, 1)
	names.pad.setControlShake(pad or 0, math.max(0, math.floor(durationMs)), math.floor(st * 255 + 0.5))
end

-- The host's stop event releases every hold (a mod's own are released by its m.stop() first).
pcall(script.onStop, function()
	for _, h in table.clone(liveHolds) do
		pcall(h.release, h)
	end
end)

-- ------------------------------------------------------------------ mod structure
-- One named type for a toggle's enable and disable lists: `if on then enable else disable` is then a
-- single type the analyzer can iterate (two inferred {() -> ()} tables form a union it cannot).
type Callbacks = { () -> () }

-- game.mod(name) registers the mod's scripts as "<name>.<part>". Handlers run inside a script, so they
-- may wait. A key handler (other than a toggle) runs as its own script "<name>.keyN", so a waiting
-- handler never delays other bindings; a press while that binding's handler still runs is ignored.
-- Toggle and onStop callbacks also run from m.stop(), which may be called outside a script: keep them
-- free of waits. The host calls m.stop() itself when it raises its stop event (plugin unload).
-- Hotkeys (rules in @gta6/hotkeys): onKey fires on press, onRelease on release (maxMs makes it a tap),
-- onHold after the action is held ms (repeatMs repeats it). opts.mods adds modifier actions that must be
-- held; the most specific chord wins. m.block disables actions every tick while opts.when is on.
--   m.onKey(game.Control.CONTEXT, fn, { mods = game.Control.SPRINT })   -- SPRINT + CONTEXT
--   m.onHold(game.Control.CONTEXT, 800, fn)                            -- hold CONTEXT 0.8 s
--   m.onRelease(game.Control.CONTEXT, fn, { maxMs = 250 })             -- tap CONTEXT
--   m.block({ game.Control.ATTACK, game.Control.AIM }, { when = menu }) -- menu: a toggle or a function
-- Where opts is accepted, a number means { pad = number } (pad: control group, default 0).
function game.mod(name: string)
	local m = { name = name, stopped = false }
	local used: { [string]: boolean } = {}
	local live: { string } = {}  -- every script name this mod registered (cancelled on stop)
	local threads: { [thread]: boolean } = setmetatable({}, { __mode = "k" }) :: any
	local keys = hotkeysLib.new()
	local blocks = {}
	local toggles = {}
	local stopHandlers = {}
	local inputRegistered = false
	local keySeq = 0
	local triggers = actionsLib.new()
	local myActions: { any } = {}
	local claims = {}
	local injecting = false
	local modalHeld = false
	local keymapHeld = false
	local myHolds: { any } = {}
	local observedGranted = false

	function m.log(msg: string)
		script.log("info", msg, name)
	end
	function m.warn(msg: string)
		script.log("warn", msg, name)
	end
	function m.error(msg: string)
		script.log("error", msg, name)
	end

	local function add(part: string, body: () -> ())
		local sname = name .. "." .. part
		local k = 2
		while used[sname] do
			sname = name .. "." .. part .. k
			k += 1
		end
		used[sname] = true
		table.insert(live, sname)
		script.register(sname, function()
			threads[coroutine.running()] = true
			body()
		end)
	end

	-- Run fn every tick until the mod stops (fn may also loop and wait itself).
	function m.loop(fn: () -> (), part: string?)
		add(part or "loop", function()
			while not m.stopped do
				fn()
				if m.stopped then
					return
				end
				script.wait(0)
			end
		end)
	end

	-- Call fn every ms of game time, only while `when` (a toggle) is on, if given.
	function m.every(ms: number, fn: () -> (), when)
		add("every", function()
			while not m.stopped do
				if when == nil or when.isOn() then
					fn()
				end
				if m.stopped then
					return
				end
				script.wait(ms)
			end
		end)
	end

	-- b.fn = { f = handler, inline = true for toggle flips (never wait) }
	local function dispatch(b)
		local h = b.fn
		if h.inline then
			h.f()
			return
		end
		b.busy = true
		keySeq += 1
		add("key" .. keySeq, function()
			local ok, err = pcall(h.f)
			b.busy = false
			if not ok then
				error(err, 0)
			end
		end)
	end

	local function readControls(query, action: number, pad: number): boolean
		return controls[query](action, pad)
	end

	local function readAction(id: number): (boolean, boolean, boolean, number)
		local p, jp, jr, _, held = input.state(id)
		return p, jp, jr, held
	end

	-- Bindings are read first, then the blocks are applied, every tick.
	local function inputLoop()
		while not m.stopped do
			for _, b in keys.poll(readControls, game.now()) do
				dispatch(b)
				if m.stopped then
					return
				end
			end
			for _, c in claims do
				local on = c.active()
				if on ~= c.on then
					c.on = on
					for _, a in c.actions do
						input.claim(a.id, on)
					end
				end
			end
			for _, t in triggers.poll(readAction, game.now()) do
				dispatch(t)
				if m.stopped then
					return
				end
			end
			for _, blk in blocks do
				if blk.active() then
					for _, a in blk.actions do
						controls.disable(a, blk.pad)
					end
				end
			end
			script.wait(0)
		end
	end

	local function ensureInput()
		if not inputRegistered then
			inputRegistered = true
			add("input", inputLoop)
		end
	end

	local function options(o): (number, { [string]: any })
		if o == nil then
			return 0, {}
		elseif type(o) == "number" then
			return o, {}
		end
		return o.pad or 0, o
	end

	local function bind(kind, key, fn: () -> (), inline: boolean, o, ms: number?, repeatMs: number?)
		local pad, opts = options(o)
		keys.add(kind, key, { f = fn, inline = inline }, pad, opts.mods, ms, repeatMs)
		ensureInput()
	end

	-- Call fn when key is just pressed (opts: pad number, or { pad, mods }).
	function m.onKey(key, fn: () -> (), opts)
		bind("press", key, fn, false, opts)
	end

	-- Call fn when key is just released (opts: { pad, mods, maxMs }; maxMs: only after a press that short).
	function m.onRelease(key, fn: () -> (), opts)
		local _, o = options(opts)
		bind("release", key, fn, false, opts, o.maxMs)
	end

	-- Call fn once key has been held ms (opts: { pad, mods, repeatMs }; repeatMs: again while still held).
	function m.onHold(key, ms: number, fn: () -> (), opts)
		local _, o = options(opts)
		bind("hold", key, fn, false, opts, ms, o.repeatMs)
	end

	-- Disable actions (one or a list) every tick while opts.when is on (a toggle, a function, or nil for
	-- always; opts.pad default 0). The mod's own bindings are read before the disable each tick; other
	-- scripts and the game see the actions disabled for the rest of that frame [GTA V semantics, not
	-- verified on GTA VI].
	function m.block(actions, opts)
		local pad, o = options(opts)
		local blk = hotkeysLib.block(actions, pad, o.when)
		table.insert(blocks, blk)
		ensureInput()
		return blk
	end

	-- An on/off switch bound to a key (opts: pad number, or { pad, mods }). Flip it with the key, or call
	-- set / flip. key = nil: no key, only set / flip (e.g. from an @gta6/ui menu through ui.defer).
	function m.toggle(key, label: string?, opts)
		local t = { key = key, label = label or name }
		local on = false
		local enable: Callbacks, disable: Callbacks = {}, {}
		function t.isOn(): boolean
			return on
		end
		function t.set(v: boolean)
			v = v == true
			if v == on then
				return
			end
			on = v
			for _, f in (if on then enable else disable) do
				f()
			end
		end
		function t.flip()
			t.set(not on)
		end
		function t.onEnable(f: () -> ())
			table.insert(enable, f)
			return f
		end
		function t.onDisable(f: () -> ())
			table.insert(disable, f)
			return f
		end
		-- stop(): switch off, running every disable callback through `guarded`.
		function t._stopOff(guarded: (() -> ()) -> ())
			if on then
				on = false
				for _, f in disable do
					guarded(f)
				end
			end
		end
		table.insert(toggles, t)
		if key ~= nil then
			bind("press", key, t.flip, true, opts)
		end
		return t
	end

	-- Opt this mod in to calling the listed natives while their re-db status is "observed", on a host without
	-- allow_unverified (sdk/docs/race.md, "Status opt-in"; G-085). Each argument is a 16-hex-digit native hash or a
	-- table of them (array or map values: the helper modules' NATIVES tables). The host admits a call only when the
	-- native was resolved with status "observed" (an unverified seed native never is). The grant lasts until the mod
	-- stops (after its onStop cleanup). The global policy is unchanged. Returns the size of the mod's grant.
	function m.allowObserved(...: any): number
		local list: { string } = {}
		local function take(v: any)
			if typeof(v) == "string" then
				table.insert(list, v)
			elseif typeof(v) == "table" then
				for _, x in v do
					take(x)
				end
			else
				error("allowObserved: expected native hashes (16 hex digits) or tables of them, got " .. typeof(v), 3)
			end
		end
		for i = 1, select("#", ...) do
			take((select(i, ...)))
		end
		local before = if observedGranted then native.allowObserved(name, {}) else 0
		local n = native.allowObserved(name, list)
		observedGranted = true
		if n ~= before then
			m.log(`observed natives allowed for this mod: {n}`)
		end
		return n
	end

	function m.onStop(fn: () -> ())
		table.insert(stopHandlers, fn)
		return fn
	end

	-- A game-style menu drawn by the game (@gta6/menu; F4 or RB + D-pad left opens it). Its keys are given back and
	-- its actions unregistered when the mod stops. Call menu.begin() ... menu.endMenu() from m.loop.
	function m.menu(title: string, style: { [string]: any }?)
		local mu = menuLib.new(title, style)
		table.insert(stopHandlers, mu.release)
		return mu
	end

	-- A named input action "<mod>.<part>" (sdk/docs/input.md). opts: default (pad token or list), key (key token
	-- or list), bindings (text; replaces default and key), analog (value 0..1 from a trigger or stick), label.
	-- gta6mod_input.ini overrides the defaults. Reads are this tick's frame: a:pressed(), a:justPressed(),
	-- a:justReleased(), a:value(), a:heldMs(), a:claimed(); a:bindings(), a:rebind(text?).
	function m.action(part: string, opts)
		opts = opts or {}
		local text = opts.bindings
		if text == nil then
			local all = tokenList(opts.default)
			for _, k in tokenList(opts.key) do
				table.insert(all, k)
			end
			text = table.concat(all, ", ")
		end
		local full = name .. "." .. part
		local id = input.register(full, if opts.analog then "analog" else "digital", text, opts.label)
		local a = { id = id, name = full }
		function a.pressed(_self): boolean
			local p = input.state(id)
			return p
		end
		function a.justPressed(_self): boolean
			local _, jp = input.state(id)
			return jp
		end
		function a.justReleased(_self): boolean
			local _, _, jr = input.state(id)
			return jr
		end
		function a.value(_self): number
			local _, _, _, v = input.state(id)
			return v
		end
		function a.heldMs(_self): number
			local _, _, _, _, h = input.state(id)
			return h
		end
		function a.claimed(_self): boolean
			local _, _, _, _, _, c = input.state(id)
			return c
		end
		function a.bindings(_self): string?
			return input.bindings(id)
		end
		function a.rebind(_self, t: string?): boolean
			return input.rebind(id, t)
		end
		table.insert(myActions, a)
		return a
	end

	-- Call fn when an action of m.action fires. opts: { on = "press" (default) | "release" | "hold", ms (hold),
	-- repeatMs (hold), maxMs (release: only after a press that short) }. fn runs in the mod's input script on the
	-- tick the action fires, so a:value() and a:heldMs() read that tick's frame; it must not wait (use m.loop).
	function m.onAction(a, fn: () -> (), opts)
		opts = opts or {}
		local kind = opts.on or "press"
		local ms = if kind == "release" then opts.maxMs else opts.ms
		triggers.add(kind, a.id, { f = fn, inline = true }, ms, opts.repeatMs)
		ensureInput()
	end

	-- While opts.when is on (a toggle, a function, or nil for always), the actions' bound inputs are held back from
	-- the game (sdk/docs/input.md, "Claiming": needs LarpCity's input page; game.input.caps() tells). Checked once
	-- per tick in the mod's input script; released when the mod stops.
	function m.claim(list, opts)
		opts = opts or {}
		local acts = if list.id ~= nil then { list } else list
		local c = { actions = acts, on = false, active = hotkeysLib.block({ 0 }, 0, opts.when).active }
		table.insert(claims, c)
		ensureInput()
		return c
	end

	-- Add pad input the game sees this tick and the next (call it every tick while it should hold): state is
	-- { buttons = game.PadBit bits, lt, rt, lx, ly, rx, ry }; nil ends it. False when the host cannot inject.
	function m.inject(state): boolean
		injecting = state ~= nil
		return input.inject(name, state)
	end

	-- Take (true) or give back (false) the input modal for this mod (sdk/docs/input.md, "Modal"): while it is held,
	-- every other mod's actions read released and their claims and injections are suspended; this mod's own actions
	-- ("<name>.*") keep working. For menus. Given back by m.stop(). False on a runtime without it (input ABI 1.0).
	function m.modal(active: boolean): boolean
		if not input.hasModal() then
			return false
		end
		local ok = input.setModal(name, active)
		if ok then
			modalHeld = active
		end
		return ok
	end

	-- Ask the host to stop (true) or resume (false) turning keys into pad input itself, for a mod that does it with
	-- m.inject (sdk/docs/input.md, "Host keymap"). Given back by m.stop(). False on a runtime without it (input ABI
	-- before 1.2). Check input.caps() bit 8 (host keymap) before injecting keys, or the host maps them a second time.
	function m.hostKeymap(active: boolean): boolean
		if not input.hasHostKeymap() then
			return false
		end
		local ok = input.setHostKeymap(name, active)
		if ok then
			keymapHeld = active
		end
		return ok
	end

	-- A hold on the drivetrain of the vehicle the player drives (sdk/docs/vehicle.md): targets set through it stay until
	-- h:release() (refreshed every tick) and are released by m.stop(). lapseMs: how long the runtime keeps a target
	-- after a missed refresh (nil / 0 = its default, 250 ms).
	function m.drivetrain(lapseMs: number?)
		local h = newHold(nil, lapseMs)
		table.insert(myHolds, h)
		return h
	end

	-- Stop the mod: cancel its scripts first (a suspended handler never resumes; models it was waiting
	-- for are released), then turn every toggle off and run onStop handlers. Each cleanup callback runs
	-- even if an earlier one fails; failures are logged and returned. If called from one of the mod's
	-- own scripts, that script ends at its next wait.
	function m.stop(): { string }
		if m.stopped then
			return {}
		end
		m.stopped = true
		for _, sname in live do
			script.cancel(sname)
		end
		for co in threads do
			releasePendingModels(co)
		end
		local errors: { string } = {}
		local function guarded(f: () -> ())
			local ok, err = pcall(f)
			if not ok then
				table.insert(errors, tostring(err))
				m.error("stop: cleanup failed: " .. tostring(err))
			end
		end
		for _, c in claims do
			if c.on then
				c.on = false
				for _, a in c.actions do
					guarded(function()
						input.claim(a.id, false)
					end)
				end
			end
		end
		if injecting then
			injecting = false
			guarded(function()
				input.inject(name, nil)
			end)
		end
		if modalHeld then
			modalHeld = false
			guarded(function()
				input.setModal(name, false)
			end)
		end
		if keymapHeld then
			keymapHeld = false
			guarded(function()
				input.setHostKeymap(name, false)
			end)
		end
		for _, a in myActions do
			guarded(function()
				input.unregister(a.id)
			end)
		end
		for _, h in myHolds do
			if h:active() then
				guarded(function()
					h:release()
				end)
			end
		end
		for _, t in toggles do
			t._stopOff(guarded)
		end
		for _, f in stopHandlers do
			guarded(f)
		end
		if observedGranted then -- after the cleanup, which may still need the granted natives
			observedGranted = false
			guarded(function()
				native.revokeObserved(name)
			end)
		end
		return errors
	end

	-- The host's stop event (plugin stop/unload, g6_luau_stop) stops the mod. Registered when the mod is
	-- created, from top-level code; a mod created after the event is not stopped by it.
	pcall(script.onStop, function()
		m.stop()
	end)

	return m
end

return table.freeze(game)
