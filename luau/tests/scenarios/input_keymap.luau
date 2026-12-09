--!strict
-- Input ABI 1.2 from Luau (sdk/docs/input.md, "Host keymap") against the mock with page extension 2:
-- g6_luau_runner sdk\luau\lib sdk\luau\tests\scenarios\input_keymap.luau 1000 --larp-page 2@0 --press KEY_G@496
local game = require("@gta6/game")
local input = game.input

local m = game.mod("k")
local failures: { string } = {}
local function check(ok: boolean, what: string)
	if not ok then
		table.insert(failures, what)
		m.error("check failed: " .. what)
	end
end

check(input.hasHostKeymap(), "input ABI 1.2 calls present")
check(input.hostKeymapHeld() == 0, "nobody holds it at start")
check(m.hostKeymap(true), "hostKeymap(true) accepted")
check(input.hostKeymapHeld("k") == 1 and input.hostKeymapHeld() == 1, "held by k")
check(input.setHostKeymap("Bad Name", true) == false, "bad owner refused")

local sawG = -1
local done = false
m.loop(function()
	local t = game.now()
	if t == 16 then
		-- 8 = host keymap, 16 = key taps (page extension 2)
		check(bit32.band(input.caps(), 8 + 16) == 8 + 16, "extension 2 caps: " .. input.caps())
	end
	if sawG < 0 and input.key(0x47) then
		sawG = t
	end
	if t >= 800 and not done then
		done = true
		check(sawG == 496, "G seen at 496, got " .. sawG)
		m.stop()
		check(input.hostKeymapHeld() == 0, "m.stop() gives it back")
		if #failures == 0 then
			m.log("PASS input_keymap")
		end
	end
end)
