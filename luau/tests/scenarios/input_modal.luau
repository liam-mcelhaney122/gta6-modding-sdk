--!strict
-- The input modal (input ABI 1.1, sdk/docs/input.md "Modal") from Luau against the mock:
-- g6_luau_runner sdk\luau\lib sdk\luau\tests\scenarios\input_modal.luau 1400 --press PAD_RB@496+200 --press PAD_RB@1008+100
-- "menu" takes the modal at 400 and gives it back at 800: its own RB action reads the first press, t.up does not;
-- the second press after the modal reaches t.up.
local game = require("@gta6/game")
local input = game.input
local Pad = game.Pad

local m = game.mod("t")
local menu = game.mod("menu")
local failures: { string } = {}
local function check(ok: boolean, what: string)
	if not ok then
		table.insert(failures, what)
		m.error("check failed: " .. what)
	end
end

check(input.hasModal(), "input ABI 1.1 (modal) available")
local up = m.action("up", { default = Pad.RB })
local nav = menu.action("nav", { default = Pad.RB })
check(not pcall(input.setModal, "x", 1 :: any), "setModal needs a boolean")

local seen = { up = {} :: { number }, nav = {} :: { number }, gate = 0 }
local done = false
m.loop(function()
	if done then
		return -- menu.nav is gone with its mod
	end
	local t = game.now()
	if t == 400 then
		check(menu.modal(true), "menu takes the modal")
		check(input.modalHeld() == 1 and input.modalHeld("menu") == 1 and input.modalHeld("t") == 0, "modalHeld")
	end
	if t == 800 then
		check(menu.modal(false), "menu gives the modal back")
	end
	if up:justPressed() then
		table.insert(seen.up, t)
	end
	if nav:justPressed() then
		table.insert(seen.nav, t)
	end
	if t == 512 then
		seen.gate = input.frame().gate
	end
	if t >= 1300 and not done then
		done = true
		check(#seen.nav >= 1 and seen.nav[1] == 496, "menu.nav read the press at 496: " .. tostring(seen.nav[1]))
		check(#seen.up == 1 and seen.up[1] == 1008, "t.up only the press after the modal: " .. tostring(seen.up[1]))
		check(bit32.band(seen.gate, 8) == 8, "frame gate shows the modal: " .. seen.gate)
		check(input.modalHeld() == 0, "nothing held at the end")
		menu.modal(true)
		menu.stop()
		check(input.modalHeld() == 0, "m.stop gives the modal back")
		if #failures == 0 then
			m.log("PASS input_modal")
		end
	end
end)
