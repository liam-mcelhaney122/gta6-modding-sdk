--!strict
-- native_menu: a game-style trainer menu drawn by the game itself (@gta6/draw + @gta6/menu), so it shows in captures
-- and needs no overlay. Twin of sdk/examples/python/trainer_native_menu.py (the same rows, keys and draw transcript).
-- Keys: F4 (or RB + D-pad left) opens and closes it; arrows / D-pad move; Enter / A selects; Left / Right change a
-- value; Backspace / B goes back. Players can rebind them in gta6mod_input.ini ("menu.native_trainer.*").
-- Offline: g6_luau_runner sdk\luau\lib sdk\luau\examples\native_menu\init.luau 1700 --press KEY_F4@96
--   --press KEY_ENTER@160 --press KEY_DOWN@224 --press KEY_ENTER@256 --press KEY_DOWN@320 --press KEY_LEFT@352
--   --press KEY_LEFT@384 --press KEY_DOWN@448 --press KEY_RIGHT@480 --press KEY_DOWN@544 --press KEY_ENTER@576
--   --press KEY_DOWN@640 --press KEY_LEFT@672 --press KEY_UP@736 --press KEY_ENTER@768 --press KEY_BACKSPACE@832
--   --press KEY_DOWN@896+600 --press KEY_BACKSPACE@1600 --print-draw

local game = require("@gta6/game")

local m = game.mod("native_trainer")
local menu = m.menu("Native Trainer") -- registers the menu keys; they are released when the mod stops

local CLOCKS = { "Morning", "Noon", "Night" }
local HOURS = { 8, 12, 22 }

-- The menu shows these values; the rows below return the new value when the player changes one.
local god = false
local timeScale = 1.0
local clockChoice = 2 -- Noon (choices count from 1 in Luau)
local maxWanted = 5

m.loop(function() -- every tick: what is drawn lasts one frame
	if not menu.begin() then -- false while the menu is closed
		return
	end

	local newGod = menu.toggle("God mode", god, "You take no damage")
	if newGod ~= god then
		god = newGod
		game.player.ped():setInvincible(god)
		m.log(if god then "god mode ON" else "god mode OFF")
	end

	if menu.button("Heal", "Back to full health") then
		game.player.ped():heal()
		m.log("healed")
	end

	local newScale = menu.slider("Time scale", timeScale, 0.25, 1.0, 0.25) -- shown as "< 1.00 >"
	if newScale ~= timeScale then
		timeScale = newScale
		game.world.setTimeScale(timeScale)
		m.log(string.format("time scale %.2f", timeScale))
	end

	local newClock = menu.choice("Clock", clockChoice, CLOCKS)
	if newClock ~= clockChoice then
		clockChoice = newClock
		game.clock.setTime(HOURS[clockChoice])
		m.log(string.format("clock %02d:00 (%s)", HOURS[clockChoice], CLOCKS[clockChoice]))
	end

	if menu.submenu("Wanted level", "Police settings") then -- a page of its own (Enter opens it, Backspace leaves)
		if menu.button("Clear wanted level") then
			game.player.clearWanted()
			m.log("wanted level cleared")
		end
		local newMax = menu.slider("Max wanted level", maxWanted, 0, 5) -- whole numbers: shown as "< 5 >"
		if newMax ~= maxWanted then
			maxWanted = newMax
			game.player.setMaxWanted(maxWanted)
			m.log(string.format("max wanted level %d", maxWanted))
		end
		menu.endSubmenu()
	end

	menu.endMenu() -- draws the menu
end)
