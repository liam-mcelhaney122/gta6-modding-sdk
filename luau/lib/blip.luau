--!nonstrict
-- @gta6/blip: map blips (ui.blip) over the MAP natives whose slots were read in the 1.0.2.1 handlers. Luau twin of
-- sdk/python/gta6mod/game/blip.py (what is missing and why is documented there and in sdk/docs/race.md).
--
--   local blip = require("@gta6/blip")
--   local b = blip.forCoords(styleHash, vector.create(x, y, z))   -- nil when the game made no blip
--   b:setPosition(nextCheckpoint)
--   b:remove()                                                    -- REMOVE_BLIP; b.id becomes 0
--
-- REMOVE_BLIP's handler reads the id through a pointer and writes 0 back when it removed the blip: the in/out int
-- code 'J' (sdk/docs/native-signatures.md). Missing: the style and sprite hashes the game's race scripts use were
-- not read; BLIP_ADD_FOR_ENTITY's slots 3-7 are unknown (not wrapped). Every native here is observed
-- (m.allowObserved(blip.NATIVES) or allow_unverified). Not run in game (gap G-132).

local names = require("@gta6/names")
local native = require("@gta6/native")

local blip = {}

blip.NATIVES = table.freeze({
	["MAP.BLIP_ADD_FOR_COORDS"] = "554D9D53F696D002",
	["MAP.SET_BLIP_SPRITE"] = "74F74D3207ED525C",
	["MAP.BLIP_ADD_MODIFIER"] = "662D364ABF16DE2F",
	["MAP.DOES_BLIP_EXIST"] = "CD82FA174080B3B1",
	["MAP.GET_BLIP_COORDS"] = "201C319797BDA603",
	["MAP.SET_BLIP_COORDS"] = "4FF674F5E23D49CE",
	["MAP.REMOVE_BLIP"] = "F2C3C9DA47AAA54A",
})

local function hashOf(v: string | number): number
	if typeof(v) == "string" then
		return native.joaat(v)
	end
	return v % 4294967296
end

local Blip = {}
Blip.__index = Blip

function blip.new(id: number)
	return setmetatable({ id = id }, Blip)
end

-- BLIP_ADD_FOR_COORDS: a blip of `style` (hash or name) at `pos`, or nil when the game returned 0.
function blip.forCoords(style: string | number, pos: vector)
	local id = names.map.blipAddForCoords(hashOf(style), pos)
	return if id ~= 0 then blip.new(id) else nil
end

function Blip:exists(): boolean
	return self.id ~= 0 and names.map.doesBlipExist(self.id)
end

function Blip:position(): vector
	return names.map.getBlipCoords(self.id)
end

function Blip:setPosition(pos: vector)
	names.map.setBlipCoords(self.id, pos)
end

-- SET_BLIP_SPRITE: sprite hash (or name); p2 is the handler's bool slot 2, meaning unknown.
function Blip:setSprite(sprite: string | number, p2: boolean?)
	names.map.setBlipSprite(self.id, hashOf(sprite), p2 == true)
end

function Blip:addModifier(modifier: string | number): boolean
	return names.map.blipAddModifier(self.id, hashOf(modifier))
end

-- REMOVE_BLIP: remove this blip. The game takes the id through a pointer and writes 0 back when it removed the
-- blip; self.id takes the value read back. True when it became 0. A blip that is already 0 is not passed.
function Blip:remove(): boolean
	if self.id == 0 then
		return false
	end
	self.id = names.map.removeBlip(self.id)
	return self.id == 0
end

blip.Blip = Blip

return table.freeze(blip)
