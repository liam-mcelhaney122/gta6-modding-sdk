--!nonstrict
-- @gta6/datastore: mod values under the game's ScriptDatastoreRoot (G-121), for UI rows to bind. Luau twin of
-- sdk/python/gta6mod/datastore.py, which states the evidence and the assumptions:
--   * keys are the case-sensitive joaat of each path segment (datastore.key("wantedInfo") == 0xF790A7D4); the
--     natives' Hash slots would lower-case a string, so this module always passes the number;
--   * datastore.container(name) is _DATABINDING_ADD_DATA_CONTAINER_FROM_PATH_BY_HASH(nil, key) (path 0 = the
--     store's default parent, as the game's scriptbase adds wantedInfo); nested containers use
--     _DATABINDING_ADD_DATA_CONTAINER_BY_HASH; values are int, float and bool only;
--   * an add returns 0 while the game's script datastore is not open: that is an error here, nothing is cached;
--   * every add is cached by (parent, key), so a key is never added twice (the game's behaviour for that is not read);
--   * top-level containers are removed at the plugin's stop event (script.onStop).
-- UNVERIFIED LIVE: the natives are observed (allow_unverified in game). Natives: call from a script, not a frame.
--
--   local datastore = require("@gta6/datastore")
--   local hud = datastore.container("myModHud")        -- ScriptDatastoreRoot.myModHud
--   local speed = hud:addFloat("speed", 0)
--   speed:set(42.5)
--   hud:remove()

local N = require("@gta6/natives")
local script = require("@gta6/script")

local D = N.DATABINDING

export type Entry = {
	parent: Container,
	name: string,
	key: number,
	id: number,
	kind: "int" | "float" | "bool",
	value: any,
	path: (self: Entry) -> string,
	set: (self: Entry, value: any) -> (),
}

export type Container = {
	parent: Container?,
	name: string,
	key: number,
	id: number,
	removed: boolean,
	children: { [number]: any },
	registry: { [number]: Container }?,
	path: (self: Container) -> string,
	container: (self: Container, name: string | number) -> Container,
	addInt: (self: Container, name: string | number, value: number?) -> Entry,
	addFloat: (self: Container, name: string | number, value: number?) -> Entry,
	addBool: (self: Container, name: string | number, value: boolean?) -> Entry,
	remove: (self: Container) -> (),
}

local datastore = {}

datastore.ROOT_NAME = "ScriptDatastoreRoot"
datastore.ROOT_KEY = 0x89143C81 -- case-sensitive joaat("ScriptDatastoreRoot"), the immediate in the root's init

local function joaatRaw(s: string): number
	local h = 0
	for i = 1, #s do
		h = bit32.band(h + string.byte(s, i), 0xFFFFFFFF)
		h = bit32.band(h + bit32.lshift(h, 10), 0xFFFFFFFF)
		h = bit32.bxor(h, bit32.rshift(h, 6))
	end
	h = bit32.band(h + bit32.lshift(h, 3), 0xFFFFFFFF)
	h = bit32.bxor(h, bit32.rshift(h, 11))
	h = bit32.band(h + bit32.lshift(h, 15), 0xFFFFFFFF)
	return h
end

-- Case-sensitive joaat of one path segment; a number is taken as is (as 32 bits).
function datastore.key(name: string | number): number
	if type(name) == "number" then
		return bit32.band(name, 0xFFFFFFFF)
	end
	if type(name) ~= "string" or name == "" or string.find(name, ".", 1, true) then
		error(string.format("a datastore key is one non-empty path segment without '.', got %s", tostring(name)), 2)
	end
	return joaatRaw(name)
end

local function label(name: string | number): string
	if type(name) == "string" then
		return name
	end
	return string.format("0x%08X", datastore.key(name))
end

local function checkId(ret: number, what: string): number
	local id = bit32.band(ret, 0xFFFFFFFF)
	if id == 0 then
		error(what .. " returned 0: the game's script datastore is not open, or the add was refused", 3)
	end
	return id
end

local function int32(v: any): number
	if type(v) ~= "number" or v ~= math.floor(v) then
		error("an int entry takes an integer number, got " .. tostring(v), 3)
	end
	if v < -0x80000000 or v > 0xFFFFFFFF then
		error("an int entry holds 32 bits, got " .. tostring(v), 3)
	end
	return if v > 0x7FFFFFFF then v - 0x100000000 else v
end

local EntryMt = {}
EntryMt.__index = EntryMt

function EntryMt.path(self: Entry): string
	return self.parent:path() .. "." .. self.name
end

function EntryMt.set(self: Entry, value: any)
	if self.parent.removed then
		error(self:path() .. ": its container was removed", 2)
	end
	if self.kind == "int" then
		local v = int32(value)
		D._DATABINDING_WRITE_DATA_INT(self.id, v)
		self.value = v
	elseif self.kind == "float" then
		if type(value) ~= "number" then
			error("a float entry takes a number", 2)
		end
		D._DATABINDING_WRITE_DATA_FLOAT(self.id, value)
		self.value = value
	else
		local v = value and true or false
		D._DATABINDING_WRITE_DATA_BOOL(self.id, v)
		self.value = v
	end
end

local ContainerMt = {}
ContainerMt.__index = ContainerMt

local function newContainer(name: string, key: number, id: number, parent: Container?): Container
	return setmetatable({ parent = parent, name = name, key = key, id = id, removed = false, children = {} }, ContainerMt) :: any
end

function ContainerMt.path(self: Container): string
	return (if self.parent then self.parent:path() else datastore.ROOT_NAME) .. "." .. self.name
end

local function live(self: Container)
	if self.removed then
		error(self:path() .. " was removed", 3)
	end
end

local function kindOf(x: any): string
	return if getmetatable(x) == ContainerMt then "container" else x.kind
end

function ContainerMt.container(self: Container, name: string | number): Container
	live(self)
	local k = datastore.key(name)
	local have = self.children[k]
	if have then
		if getmetatable(have) ~= ContainerMt then
			error(string.format("%s: key 0x%08X is already a %s", self:path(), k, kindOf(have)), 2)
		end
		return have
	end
	local id = checkId(D._DATABINDING_ADD_DATA_CONTAINER_BY_HASH(self.id, k), self:path() .. ": add container")
	local c = newContainer(label(name), k, id, self)
	self.children[k] = c
	return c
end

local function add(self: Container, name: string | number, kind: "int" | "float" | "bool", value: any): Entry
	live(self)
	local k = datastore.key(name)
	local have = self.children[k]
	if have then
		if kindOf(have) ~= kind then
			error(string.format("%s: key 0x%08X is already a %s", self:path(), k, kindOf(have)), 3)
		end
		return have
	end
	local ret, v
	if kind == "int" then
		v = int32(value or 0)
		ret = D._DATABINDING_ADD_DATA_INT_BY_HASH(self.id, k, v)
	elseif kind == "float" then
		v = value or 0
		if type(v) ~= "number" then
			error("a float entry takes a number", 3)
		end
		ret = D._DATABINDING_ADD_DATA_FLOAT_BY_HASH(self.id, k, v)
	else
		v = value and true or false
		ret = D._DATABINDING_ADD_DATA_BOOL_BY_HASH(self.id, k, v)
	end
	local e = setmetatable({
		parent = self, name = label(name), key = k, id = checkId(ret, self:path() .. ": add " .. kind), kind = kind, value = v,
	}, EntryMt) :: any
	self.children[k] = e
	return e
end

function ContainerMt.addInt(self: Container, name: string | number, value: number?): Entry
	return add(self, name, "int", value)
end

function ContainerMt.addFloat(self: Container, name: string | number, value: number?): Entry
	return add(self, name, "float", value)
end

function ContainerMt.addBool(self: Container, name: string | number, value: boolean?): Entry
	return add(self, name, "bool", value)
end

local function markRemoved(c: Container)
	for _, ch in c.children do
		if getmetatable(ch) == ContainerMt then
			ch.removed = true
			markRemoved(ch)
		end
	end
end

-- _DATABINDING_REMOVE_DATA_ENTRY(id) for this container (its children go with it in the game's tree [assumption]);
-- a second call does nothing.
function ContainerMt.remove(self: Container)
	if self.removed then
		return
	end
	self.removed = true
	markRemoved(self)
	if self.parent then
		self.parent.children[self.key] = nil
	elseif self.registry then
		self.registry[self.key] = nil
	end
	D._DATABINDING_REMOVE_DATA_ENTRY(self.id)
end

local roots: { [number]: Container } = {}
local stopHooked = false

-- ScriptDatastoreRoot.<name>: added on first use, then cached; removed at the plugin's stop event.
function datastore.container(name: string | number): Container
	if not stopHooked then
		stopHooked = true
		pcall(script.onStop, function()
			local list = {}
			for _, c in roots do
				table.insert(list, c)
			end
			for _, c in list do
				c:remove()
			end
		end)
	end
	local k = datastore.key(name)
	local have = roots[k]
	if have then
		return have
	end
	local id = checkId(D._DATABINDING_ADD_DATA_CONTAINER_FROM_PATH_BY_HASH(nil, k),
		datastore.ROOT_NAME .. "." .. label(name) .. ": add container")
	local c = newContainer(label(name), k, id, nil)
	c.registry = roots
	roots[k] = c
	return c
end

return datastore
