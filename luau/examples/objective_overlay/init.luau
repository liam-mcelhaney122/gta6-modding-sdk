--!strict
-- objective_overlay: show a mission objective line for a second and draw a dark bar behind it while the game
-- reports it displayed (Luau twin of sdk/examples/python/objective_overlay.py). ui.objective,
-- ui.objectiveDisplayed and game.draw.rect are static evidence only (medium, unverified live, G-087); the bar
-- assumes GTA V's 0..1 screen units, not confirmed for GTA VI.
-- Offline: g6_luau_runner sdk\luau\lib sdk\luau\examples\objective_overlay\init.luau 2000 --press INPUT_CONTEXT@496

local game = require("@gta6/game")
local ui = require("@gta6/ui")

-- Config: GTA VI input action (sdk/docs/api/controls.md). Default pad buttons: sdk/docs/api/control_bindings.md (no keyboard defaults in this build).
local KEY_SHOW = game.Control.CONTEXT -- D-pad right (PAD_LRIGHT) in all three layouts
local TEXT = "Reach the marker"
local SHOW_MS = 1000
local BAR_X, BAR_Y, BAR_W, BAR_H = 0.5, 0.08, 0.32, 0.05 -- centre, size (GTA V screen units, unconfirmed in GTA VI)
local BAR_COLOR = { 0, 0, 0, 160 }

local m = game.mod("objective_overlay")
local shown = false

m.onKey(KEY_SHOW, function()
	ui.objective(TEXT, SHOW_MS)
	m.log("objective set")
end)

m.loop(function()
	local now = ui.objectiveDisplayed()
	if now then
		game.draw.rect(BAR_X, BAR_Y, BAR_W, BAR_H, BAR_COLOR) -- a draw item lasts one frame: draw it every tick
	end
	if now ~= shown then
		shown = now
		m.log(if now then "objective displayed" else "objective gone")
	end
end)
