--!strict
-- The input layer from Luau (sdk/docs/input.md) against the mock with the simulated LarpCity page:
-- g6_luau_runner sdk\luau\lib sdk\luau\tests\scenarios\input_page.luau 2000 --larp-page 1@0 --press PAD_RB@496+200 --axis PAD_LT=0:1@1008+160 --press PAD_X@1504
local game = require("@gta6/game")
local input = game.input
local Pad, PadBit = game.Pad, game.PadBit

local m = game.mod("t")
local failures: { string } = {}
local function check(ok: boolean, what: string)
	if not ok then
		table.insert(failures, what)
		m.error("check failed: " .. what)
	end
end

check(input.available(), "input available")
check(not pcall(m.action, "bad", { bindings = "PAD_NOPE" }), "bad binding refused")
local up = m.action("up", { default = Pad.RB, key = game.Key.PGUP })
local clutch = m.action("clutch", { default = game.threshold(Pad.LT, 0.3), analog = true })
local chord = m.action("chord", { bindings = game.chord(Pad.LB, Pad.A) })
check(up:bindings() == "PAD_RB, KEY_PGUP", "canonical bindings: " .. tostring(up:bindings()))
check(chord:bindings() == "PAD_LB+PAD_A", "chord text")
m.claim(up)

local seen = { press = -1, release = -1, held = -1, clutchAt = -1, clutchMax = 0, x = false, lastValue = 0 }
m.onAction(up, function()
	seen.press = game.now()
end)
m.onAction(up, function()
	seen.release = game.now()
	seen.held = up:heldMs()
end, { on = "release" })

local done = false
m.loop(function()
	local t = game.now()
	if t == 16 then
		check(bit32.band(input.caps(), 5) == 5, "page caps: " .. input.caps())
	end
	if t == 512 then
		check(up:claimed(), "claimed")
	end
	local v = clutch:value()
	if t >= 1008 and t <= 1168 then
		check(v >= seen.lastValue, "ramp rises at " .. t)
		seen.lastValue = v
	end
	if clutch:justPressed() then
		seen.clutchAt = t
	end
	if v > seen.clutchMax then
		seen.clutchMax = v
	end
	if t == 1504 then
		local pad = input.pad(0)
		seen.x = pad.connected and bit32.band(pad.buttons, PadBit.X) ~= 0
		check(m.inject({ buttons = PadBit.A, rt = 0.5 }), "inject accepted with the page")
	end
	if t >= 1800 and not done then
		done = true
		check(seen.press == 496, "press at 496, got " .. seen.press)
		check(seen.release == 704 and seen.held == 208, "release at 704 after 208 ms, got " .. seen.release .. " / " .. seen.held)
		-- LT 0 -> 1 over 160 ms from 1008: 0.375 at 1068 crosses 0.30 on the tick at 1056 (0.3)
		check(seen.clutchAt == 1056, "clutch pressed at 1056, got " .. seen.clutchAt)
		check(seen.clutchMax == 1, "clutch reaches 1.0, got " .. seen.clutchMax)
		check(seen.x, "raw pad 0 shows X at 1504")
		local f = input.frame()
		check(f.gate == 0 and f.frame > 0, "frame info")
		if #failures == 0 then
			m.log("PASS input_page")
		end
	end
end)
