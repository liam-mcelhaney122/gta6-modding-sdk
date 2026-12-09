--!strict
-- draw_menu: @gta6/draw's functions and the checks of sdk/tests/c/menu_mock_test.cpp for @gta6/menu, through the mock
-- (real draw and input engines). The runner presses the keys and checks the draw transcript (--expect-draw); this
-- script checks values and logs "PASS draw_menu" (see sdk/CMakeLists.txt and sdk/luau/build.cmd for the command).
-- Key timeline (ms): F4 48 | Enter 96 | Down 128, Enter 160 | Down 192, Right 224 256 | Down 288, Right 320 352 384 |
-- Up 416 448 480 512 | Enter 544, Enter 576 | Down x15 from 608 every 32 | Down 1088 held 640 | Backspace 1760 1792 |
-- F4 1824.

local draw = require("@gta6/draw")
local menuLib = require("@gta6/menu")
local script = require("@gta6/script")

local failed = 0
local function check(ok: boolean, what: string)
	if not ok then
		failed += 1
		script.log("error", "FAIL " .. what)
	end
end

-- ---- @gta6/draw (first tick: drawing belongs in a script)
local function drawChecks()
	check(draw.available(), "available")
	check(draw.rgba(255, 0, 0) == 0xFF0000FF and draw.rgba(1, 2, 3, 4) == 0x01020304, "rgba")
	check(draw.hex(0x2F6FB0) == 0x2F6FB0FF and draw.hex(0x2F6FB0, 16) == 0x2F6FB010, "hex")
	check(draw.withAlpha(draw.white, 0) == 0xFFFFFF00, "withAlpha")
	check(draw.red == 0xE03232FF and draw.transparent == 0, "named colours")
	check(draw.rect(10, 10, 5, 5, draw.rgba(1, 2, 3)), "rect")
	check(draw.rect(10, 10, 5, 5, draw.transparent), "alpha 0 draws nothing but succeeds")
	check(not draw.rect(0, 0, 0, 10, draw.white) and draw.status() == "invalid argument", "no size")
	check(draw.outline(100, 100, 50, 20, 2, draw.green), "outline")
	local w, h = draw.textSize("Hello")
	check(w > 0 and h > 0, "textSize")
	local bw = draw.textSize("Hello", { size = 64, bold = true })
	check(bw > w, "a larger style measures larger")
	check(draw.text("Hello", 600, 600, draw.yellow, { size = 40, shadow = true, align = "right" }), "text")
	check(not pcall(draw.text, "x", 0, 0, nil, { align = "middle" }), "a bad align is an error")
	check(not pcall(draw.text, "x", 0, 0, nil, { font = 12 } :: any), "a font that is not a string is an error")
	check(draw.createImage(2, 2, "abc") == nil and draw.status() == "invalid argument", "short pixels refused")
	local id = draw.createImage(2, 2, string.rep("\255\0\0\255", 4))
	check(id ~= nil, "createImage from a string")
	local buf = buffer.create(16)
	buffer.fill(buf, 0, 255)
	local id2 = draw.createImage(2, 2, buf)
	check(id2 ~= nil, "createImage from a buffer")
	if id and id2 then
		check(draw.image(id, 10, 20, 30, 40), "image")
		check(draw.imageEx(id, 10, 20, 30, 40, { rotation = 45, tint = draw.grey, u1 = 0.5 }), "imageEx")
		check(draw.destroyImage(id2) and not draw.destroyImage(id2), "destroyImage once")
	end
	check(draw.layer(3) and not draw.layer(12), "layer")
	local s = draw.screen()
	check(s.width == 1920 and s.height == 1080 and s.itemsLeft < 200 and s.frame > 0, "screen")
end

-- ---- @gta6/menu: the C++ test's menu
local menu = menuLib.new("Test Trainer")
local god, healed, spawned = false, false, false
local speed, weather, items = 1.0, 1, 3
local closedAfterBack, budgetOk = false, false

script.register("draw_menu", function()
	drawChecks()
	script.wait(0)
	while true do
		local now = script.now()
		local open = menu.begin()
		if open then
			god = menu.toggle("God mode", god, "You take no damage")
			if menu.button("Heal") then
				healed = true
			end
			speed = menu.slider("Speed", speed, 0.5, 3.0, 0.25)
			weather = menu.choice("Weather", weather, { "Sunny", "Rain", "Fog" })
			if menu.submenu("Vehicles", "Spawn and fix vehicles") then
				if menu.button("Spawn a car") then
					spawned = true
					items = 20 -- a long page: 1 + 20 rows, 10 visible
				end
				for i = 0, items - 1 do
					menu.info("Slot " .. i, "empty")
				end
				menu.endSubmenu()
			end
			menu.endMenu()
			if now >= 1856 then
				budgetOk = draw.screen().itemsLeft > 140
			end
		end
		if now >= 1808 and now < 1824 then
			closedAfterBack = not menu.isOpen()
		end
		if now >= 1872 then
			break
		end
		script.wait(0)
	end
	check(god, "Enter on 'God mode' turns it on")
	check(healed, "Enter on 'Heal' fires the button")
	check(speed == 1.5, "Right steps the slider")
	check(weather == 1, "choice cycles and wraps")
	check(spawned, "button in the submenu")
	check(closedAfterBack, "Backspace on the main page closes the menu")
	check(budgetOk and menu.isOpen(), "reopened; few draw entries")
	menu.release()
	if failed == 0 then
		script.log("info", "PASS draw_menu")
	end
end)
