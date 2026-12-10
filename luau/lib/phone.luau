--!strict
-- @gta6/phone: phone events over @gta6/ui's app reads (API 0.10; sdk/docs/ui_apps.md, "Phone events"). The Luau twin
-- of sdk/python/gta6mod/phone.py, which states the rules:
--   opened  the cellphone app became active (the first poll that sees it open counts)
--   screen  while open, the state on top of its flow stack changed
--   closed  it became inactive ("screen" is the last state seen while open)
--   A read whose why is not "ok" / "not_registered" keeps the last known state (no flapping on a bad frame).
-- "Open" is the game's own IsActive of app "cellphone". Only PHONE_STATE_CAMERA is a state the game's code compares;
-- phone.stateName(h) names other values from a candidate list (not confirmed screen ids). Nothing here draws.
--
--   local phone = require("@gta6/phone")
--   phone.onChange(function(ev) script.log("info", ev.kind .. " " .. phone.stateLabel(ev.screen)) end)

local ui = require("@gta6/ui")
local script = require("@gta6/script")
local native = require("@gta6/native")

export type Event = { kind: "opened" | "closed" | "screen", screen: number, previous: number, atMs: number }
export type Watcher = {
	app: number,
	open: boolean,
	screen: number,
	seen: boolean,
	feed: (self: Watcher, info: ui.AppInfo, now: number) -> { Event },
	poll: (self: Watcher) -> { Event },
}

local phone = {}

phone.APP_CELLPHONE = 0xC44A10D7 -- joaat("cellphone")
phone.APP_SHOP_MENU = 0x4CE02008 -- joaat("shop_menu")
phone.PHONE_STATE_CAMERA = 0x4AA67983 -- joaat("phone_app_camera")

-- Candidate state and link names of the phone flow (findings/phone/01 §2, 02 §3/§5); the same list as gta6mod.ui_apps.
-- home_screen (0xEDD9ECCD) is the state after a launch at the default entry (live, 2026-12-09).
local NAMES = {
	"phone_app_camera", "home_screen", "phone_launcher", "app_homescreen_view", "phone_host", "disable_back_on_exit",
	"contacts_main", "contacts_all", "contacts_dial", "contact_details",
	"text_messenger_chat_list", "text_messenger_chat", "text_messenger_media_modal",
	"app_calls", "load_into_phone_host", "exit_app", "code_generated_resource_loader",
	"to_app_contacts", "to_app_text_messenger", "to_app_news", "to_app_social_media", "to_app_payment",
	"to_app_fitness", "to_app_gallery", "to_app_payment_video", "to_app_property_management", "to_app_taxi",
	"to_app_settings", "to_app_dating", "to_app_calls", "to_app_camera", "to_app_weather", "to_app_crypto",
	"to_app_vehicle_management", "to_app_texture_display_only", "default",
}
local byHash: { [number]: string } = { [phone.APP_CELLPHONE] = "cellphone", [phone.APP_SHOP_MENU] = "shop_menu" }
for _, n in NAMES do
	byHash[native.joaat(n)] = n
end

-- A candidate name for a state hash, or nil.
function phone.stateName(h: number): string?
	return byHash[h]
end

-- The name when known, else 0x hex.
function phone.stateLabel(h: number): string
	return byHash[h] or string.format("0x%08X", h)
end

local Watcher = {}
Watcher.__index = Watcher

-- A watcher of one app (default: the phone). feed() is pure (tests drive it); poll() reads once.
function phone.watcher(app: ui.AppId?): Watcher
	local id: number
	if app == nil then
		id = phone.APP_CELLPHONE
	elseif type(app) == "string" then
		id = native.joaat(app)
	else
		id = app :: number
	end
	local w = { app = id, open = false, screen = 0, seen = false }
	return (setmetatable(w, Watcher) :: any) :: Watcher
end

function Watcher.feed(self: Watcher, info: ui.AppInfo, now: number): { Event }
	local out: { Event } = {}
	if info.why ~= "ok" and info.why ~= "not_registered" then
		return out
	end
	local isOpen = info.active
	local screen = if isOpen then info.state else 0
	if isOpen and not self.open then
		table.insert(out, { kind = "opened", screen = screen, previous = 0, atMs = now })
	elseif not isOpen and self.open and self.seen then
		table.insert(out, { kind = "closed", screen = self.screen, previous = self.screen, atMs = now })
	elseif isOpen and screen ~= self.screen then
		table.insert(out, { kind = "screen", screen = screen, previous = self.screen, atMs = now })
	end
	self.open = isOpen
	self.seen = true
	if isOpen then
		self.screen = screen
	end
	return out
end

function Watcher.poll(self: Watcher): { Event }
	return self:feed(ui.appInfo(self.app), script.now())
end

local handlers: { (Event) -> () } = {}
local started = false

-- fn(ev) for every phone event, polled once per script tick by the script "gta6.phone" (started on the first call).
function phone.onChange(fn: (Event) -> ())
	table.insert(handlers, fn)
	if started then
		return
	end
	started = true
	local w = phone.watcher()
	script.register("gta6.phone", function()
		while true do
			for _, ev in w:poll() do
				for _, h in handlers do
					h(ev)
				end
			end
			script.wait(0)
		end
	end)
end

function phone.isOpen(): boolean
	return ui.appIsActive(phone.APP_CELLPHONE)
end

-- The phone's state while it is open, else 0.
function phone.screen(): number
	local i = ui.appInfo(phone.APP_CELLPHONE)
	return if i.active then i.state else 0
end

-- Launch the phone at an entry point (nil = its default; e.g. "to_app_contacts"). ok, status, the game's answer.
function phone.open(entry: ui.AppId?): (boolean, string, number)
	return ui.appLaunch(phone.APP_CELLPHONE, entry)
end

function phone.close(): (boolean, string)
	return ui.appClose(phone.APP_CELLPHONE)
end

return phone
