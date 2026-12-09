--!strict
-- phone_log: what the game's phone does, from the SDK alone (no offsets, no hooks of its own, nothing drawn). Luau twin
-- of sdk/examples/python/phone_log.py (same log lines). Docs: sdk/docs/ui_apps.md.
-- At start it logs whether the UI-app layer is there and what it may do; then every phone event: opened (with the
-- screen it opened on), screen changes while open, closed (with the last screen). Known candidate names are printed
-- instead of the hash (phone.stateLabel); the camera is the one state the game's own code checks.
-- Offline: g6_luau_runner sdk\luau\lib sdk\luau\examples\phone_log\init.luau 2500 --phone open@496 --phone contacts_main@1008 --phone phone_app_camera@1504 --phone close@2000

local game = require("@gta6/game")
local ui = require("@gta6/ui")
local phone = require("@gta6/phone")

local m = game.mod("phonelog")

local function yesNo(b: boolean): string
	return if b then "yes" else "no"
end

if not ui.appsAvailable() then
	m.log("ui apps: not available (runtime older than API 0.10)")
else
	local i = ui.appInfo(phone.APP_CELLPHONE)
	local caps = ui.appCaps()
	m.log(string.format("ui apps: read %s, launch %s, close %s; phone %s (why %s)", yesNo(bit32.band(caps, 1) ~= 0),
		yesNo(bit32.band(caps, 2) ~= 0), yesNo(bit32.band(caps, 4) ~= 0),
		if i.registered then "registered" else "not registered", i.why))
end

phone.onChange(function(ev: phone.Event)
	if ev.kind == "opened" then
		m.log("phone opened on " .. phone.stateLabel(ev.screen))
	elseif ev.kind == "screen" then
		m.log("phone screen " .. phone.stateLabel(ev.previous) .. " -> " .. phone.stateLabel(ev.screen))
	else
		m.log("phone closed (last screen " .. phone.stateLabel(ev.screen) .. ")")
	end
end)
