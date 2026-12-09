--!strict
-- The game's UI apps from Luau (sdk/docs/ui_apps.md): @gta6/ui's app reads and calls on the mock registry, the
-- launch/close gates, and @gta6/phone's events against the scenario's --phone events:
-- g6_luau_runner sdk\luau\lib sdk\luau\tests\scenarios\phone.luau 1200 --phone open@96 --phone contacts_main@208 --phone 0x4AA67983@304 --phone close@400
local game = require("@gta6/game")
local ui = require("@gta6/ui")
local phone = require("@gta6/phone")
local native = require("@gta6/native")

local m = game.mod("t")
local failures: { string } = {}
local function check(ok: boolean, what: string)
	if not ok then
		table.insert(failures, what)
		m.error("check failed: " .. what)
	end
end

local CONTACTS = native.joaat("contacts_main")
local seen: { string } = {}
local times: { number } = {}
phone.onChange(function(ev)
	table.insert(seen, string.format("%s %08X %08X", ev.kind, ev.screen, ev.previous))
	table.insert(times, ev.atMs)
end)

-- reads, constants, the list
check(ui.appsAvailable(), "the host has the UI-app layer")
check(ui.appCaps() == 7, "mock caps: read, launch, close")
local ids = ui.appList()
check(#ids == 2 and ids[1] == phone.APP_SHOP_MENU and ids[2] == phone.APP_CELLPHONE, "registry: shop_menu, cellphone (ascending)")
local i = ui.appInfo("cellphone")
check(i.registered and not i.active and i.state == phone.APP_CELLPHONE and i.stackDepth == 0 and i.why == "ok", "phone closed")
check(ui.appInfo(0x12345678).why == "not_registered", "unknown id")
check(phone.stateName(phone.PHONE_STATE_CAMERA) == "phone_app_camera" and phone.stateLabel(5) == "0x00000005", "names")

-- the pure watcher
local w = phone.watcher()
local function fake(active: boolean, state: number, why: string?): ui.AppInfo
	return { app = phone.APP_CELLPHONE, bound = true, registered = true, active = active, running = active, state = state,
		stackDepth = 0, flags = 0, blocker = 0, phase = 0, why = why or "ok" }
end
check(#w:feed(fake(false, 0), 0) == 0, "closed: nothing")
local e = w:feed(fake(true, CONTACTS), 1)
check(#e == 1 and e[1].kind == "opened" and e[1].screen == CONTACTS, "opened")
check(#w:feed(fake(false, 0, "bad_app"), 2) == 0, "a bad read keeps the state")
e = w:feed(fake(true, phone.PHONE_STATE_CAMERA), 3)
check(#e == 1 and e[1].kind == "screen" and e[1].previous == CONTACTS, "screen")
e = w:feed(fake(false, phone.APP_CELLPHONE), 4)
check(#e == 1 and e[1].kind == "closed" and e[1].screen == phone.PHONE_STATE_CAMERA, "closed")

local done = false
m.loop(function()
	local t = game.now()
	if t == 112 then
		check(phone.isOpen() and phone.screen() == phone.APP_CELLPHONE, "open on its own id")
	elseif t == 496 then
		check(not phone.isOpen() and phone.screen() == 0, "closed by the scenario")
		-- calls from a script tick (the mock's plugin tick)
		local ok, st, r = phone.open("to_app_contacts")
		check(ok and st == "ok" and r == 0, "launch: " .. st)
		check(ui.appState(phone.APP_CELLPHONE) == native.joaat("to_app_contacts"), "launched at the entry point")
		local ok2, st2 = ui.appClose("cellphone", true)
		check(not ok2 and string.find(st2, "gated", 1, true) ~= nil, "close flag 1 gated: " .. st2)
		check(ui.appIsActive(phone.APP_CELLPHONE), "a refused close changed nothing")
		local ok3, st3 = ui.appLaunch(0x12345678)
		check(not ok3 and st3 == "app not registered", "launch of an unknown app: " .. st3)
	elseif t == 608 then
		local ok, st = phone.close()
		check(ok and st == "ok", "close: " .. st)
	elseif t == 1104 and not done then
		done = true
		local want = {
			string.format("opened %08X %08X", phone.APP_CELLPHONE, 0),
			string.format("screen %08X %08X", CONTACTS, phone.APP_CELLPHONE),
			string.format("screen %08X %08X", phone.PHONE_STATE_CAMERA, CONTACTS),
			string.format("closed %08X %08X", phone.PHONE_STATE_CAMERA, phone.PHONE_STATE_CAMERA),
			string.format("opened %08X %08X", native.joaat("to_app_contacts"), 0),
			string.format("closed %08X %08X", native.joaat("to_app_contacts"), native.joaat("to_app_contacts")),
		}
		check(#seen == #want, string.format("%d events, want %d", #seen, #want))
		for k, v in want do
			check(seen[k] == v, string.format("event %d: %s, want %s", k, tostring(seen[k]), v))
		end
		-- scenario events land on their tick; a launch / close made by a script is seen on that tick or the next
		-- (the poll script may tick before the script that called)
		check(times[1] == 96 and times[2] == 208 and times[3] == 304 and times[4] == 400, "scenario event times")
		check((times[5] == 496 or times[5] == 512) and (times[6] == 608 or times[6] == 624), "call event times")
		if #failures == 0 then
			m.log("PASS phone")
		end
	end
end)
