--!strict
-- manual_shift_input: the input side of a manual gearbox (Forza Horizon style): shift up, shift down and a clutch
-- that is a button or an analog trigger, as mod actions (Luau twin of sdk/examples/python/manual_shift_input.py).
-- It only logs gears; it does not drive a vehicle. Docs: sdk/docs/input.md.
-- Offline: g6_luau_runner sdk\luau\lib sdk\luau\examples\manual_shift_input\init.luau 3500 --press PAD_RB@496 --press KEY_2@1008 --press PAD_LB@1504 --press KEY_1@2000 --press PAD_A@2496+300 --focus 0@3008 --press PAD_RB@3104 --focus 1@3200

local game = require("@gta6/game")
local Pad, Key = game.Pad, game.Key

-- Default bindings: our choice, not game facts (sdk/docs/input.md, "Default bindings"). The keys 1, 2 and 3 are
-- not bound by LarpCity's Classic PC controls.ini profile; gta6mod_input.ini rebinds all three
-- (e.g. mt.clutch = PAD_LT, KEY_3 for an analog clutch on the left trigger).
local m = game.mod("mt")
local shiftUp = m.action("shift_up", { default = Pad.RB, key = Key["2"], label = "Shift up" })
local shiftDown = m.action("shift_down", { default = Pad.LB, key = Key["1"], label = "Shift down" })
local clutch = m.action("clutch", { default = Pad.A, key = Key["3"], analog = true, label = "Clutch (button or trigger)" })

local GEARS = { "R", "N", "1", "2", "3", "4", "5", "6" }
local gear = 2 -- N

local function inVehicle(): boolean
	return game.player.ped():inVehicle()
end

-- While driving, the paddles and the clutch do not reach the game (needs LarpCity's input page).
m.claim({ shiftUp, shiftDown, clutch }, { when = inVehicle })

if bit32.band(game.input.caps(), 1) ~= 0 then
	m.log("input: claiming available")
else
	m.log("input: claiming unavailable (no LarpCity input page)")
end

m.onAction(shiftUp, function()
	if gear < #GEARS then
		gear += 1
		m.log(string.format("gear up: %s -> %s", GEARS[gear - 1], GEARS[gear]))
	else
		m.log("gear up: already in " .. GEARS[gear])
	end
end)

m.onAction(shiftDown, function()
	if gear > 1 then
		gear -= 1
		m.log(string.format("gear down: %s -> %s", GEARS[gear + 1], GEARS[gear]))
	else
		m.log("gear down: already in " .. GEARS[gear])
	end
end)

m.onAction(clutch, function()
	m.log(string.format("clutch in (%.2f)", clutch:value()))
end)

m.onAction(clutch, function()
	m.log(string.format("clutch out after %d ms", clutch:heldMs()))
end, { on = "release" })
