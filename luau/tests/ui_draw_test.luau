--!strict
-- @gta6/ui draw (HUD drawing, UI ABI 1.1) against the mock UI: every primitive draws inside ui.hud, bad input raises
-- (the rules of runtime/src/ui_draw_check.h), calls outside a frame return false, textSize/viewport work anywhere.
-- Run: g6_luau_runner sdk\luau\lib sdk\luau\tests\ui_draw_test.luau 3000 --press 51@480 --expect-clean --expect-log "PASS ui_draw_test"
-- The exact transcript lines are covered by examples/hud_gauge (--expect-ui-log sdk\tests\ui\hud_gauge.ui.txt) and the
-- Python tests (sdk/tests/python/test_ui_draw.py, which also run the C mock).

local script = require("@gta6/script")
local ui = require("@gta6/ui")
local draw = ui.draw

assert(draw.available(), "the mock host draws")
assert(draw.rgba(1, 2, 3, 4) == 0x04030201 and draw.rgba(255, 0, 0) == 0xFF0000FF, "rgba packs r in the low byte")
assert(draw.WHITE == 0xFFFFFFFF and draw.BLACK == 0xFF000000, "constants")
assert(draw.line(0, 0, 1, 1, draw.WHITE) == false, "outside a frame: not drawn")
assert(not pcall(draw.line, 0 / 0, 0, 1, 1, draw.WHITE), "bad input raises outside a frame too")
local w, h = draw.textSize("8888")
assert(w == 28 and h == 13, `textSize with the mock font: {w} x {h}`)
w, h = draw.textSize("8888\n88", 26)
assert(w == 56 and h == 52, `textSize scales and counts lines: {w} x {h}`)
local vp = draw.viewport()
assert(vp and vp.width == 1920 and vp.height == 1080 and vp.dpiScale == 1 and vp.fontSize == 13, "viewport")

local frames, drawnAll, badAll = 0, false, false
local nan, inf = 0 / 0, math.huge
local bad: { () -> () } = {
	function() draw.line(nan, 0, 1, 1, draw.WHITE) end,
	function() draw.line(0, 0, inf, 1, draw.WHITE) end,
	function() draw.line(0, 0, 2e6, 1, draw.WHITE) end,
	function() draw.line(0, 0, 1e39, 1, draw.WHITE) end,
	function() draw.line(0, 0, 1, 1, draw.WHITE, 0) end,
	function() draw.line(0, 0, 1, 1, draw.WHITE, 300) end,
	function() draw.line(0, 0, 1, 1, { 1, nan, 0 }) end,
	function() draw.line(0, 0, 1, 1, 2 ^ 32) end,
	function() draw.line(0, 0, 1, 1, 0.5) end,
	function() draw.polyline({ { 1, 1 } }, draw.WHITE) end,
	function() draw.polyline({ { 1, 1 }, { 2 } }, draw.WHITE) end,
	function() draw.convexPolyFilled({ { 1, 1 }, { 2, 2 } }, draw.WHITE) end,
	function() draw.circle(0, 0, -1, draw.WHITE) end,
	function() draw.circle(0, 0, 1, draw.WHITE, { segments = 2 }) end,
	function() draw.circleFilled(0, 0, 1, draw.WHITE, { segments = 513 }) end,
	function() draw.circleFilled(0, 0, 1, draw.WHITE, { segments = 3.5 }) end,
	function() draw.arc(0, 0, 1, 0, 1e5, draw.WHITE) end,
	function() draw.ringFilled(0, 0, 5, 5, 0, 1, draw.WHITE) end,
	function() draw.rect(0, 0, 1, 1, draw.WHITE, { rounding = -1 }) end,
	function() draw.rectFilled(0, 0, nan, 1, draw.WHITE) end,
	function() draw.text(0, 0, "x", { size = 0.5 }) end,
	function() draw.text(0, 0, "x", { size = 600 }) end,
	function() draw.text(0, 0, string.rep("x", 4097)) end,
	function() draw.text(0, 0, "x", { align = "middle" }) end,
	function() draw.setLayer("top") end,
	function() draw.pushClipRect(0, 0, nan, 1) end,
	function() draw.rgba(256, 0, 0) end,
}

assert(ui.hud("draw_test", function(frame)
	frames += 1
	assert(not frame.menuOpen or frame.menuOpen, "a frame")
	local ok = true
	ok = ok and draw.rectFilled(10, 20, 110, 70, draw.rgba(255, 255, 0), { rounding = 4 })
	ok = ok and draw.pushClipRect(0, 0, 50, 60)
	ok = ok and draw.line(1, 2, 300, 400, { 1, 0, 0 }, 2.5)
	ok = ok and draw.popClipRect()
	ok = ok and draw.polyline({ { 1, 1 }, { 5, 9 }, { 9, 1 } }, { 0, 1, 0, 0.5 }, { thickness = 1.5, closed = true })
	ok = ok and draw.convexPolyFilled({ { 100, 18 }, { 102.6, 100 }, { 97.4, 100 } }, draw.rgba(255, 59, 48))
	ok = ok and draw.circle(500, 400, 20, draw.WHITE, { thickness = 2, segments = 32 })
	ok = ok and draw.circleFilled(500, 400, 5.5, draw.BLACK)
	ok = ok and draw.arc(500, 400, 30, -math.pi, 0, { 0, 0, 1 }, { thickness = 3 })
	ok = ok and draw.ringFilled(500, 400, 20, 28, 0, math.pi / 2, draw.rgba(255, 0, 255, 128), { segments = 16 })
	ok = ok and draw.rect(410, 440, 470, 470, draw.WHITE, { rounding = 4, thickness = 1 })
	ok = ok and draw.setLayer("foreground")
	ok = ok and draw.text(560, 330, "N", { size = 24, align = "center", valign = "middle" })
	ok = ok and draw.text(400, 250, "rpm\nx1000", { color = { 1, 1, 1, 0.65 }, align = "right", valign = "bottom" })
	ok = ok and draw.text(0, 0, string.rep("x", 4096), { size = 512 }) -- the limits are inclusive
	ok = ok and draw.line(-1e6, 1e6, 0, 0, draw.WHITE, 256)
	drawnAll = ok
	local raised = 0
	for _, f in bad do
		if not pcall(f) then
			raised += 1
		end
	end
	badAll = raised == #bad
	local tw, th = draw.textSize("N", 24)
	assert(tw > 0 and th == 24, "textSize inside a frame")
end), "ui.hud registered")
assert(not pcall(ui.hud, "draw_test", function() end), "a duplicate name is an error")

script.register("ui_draw_test.check", function()
	script.wait(500)
	assert(frames > 10, `frames ran ({frames})`)
	assert(drawnAll, "every primitive drew")
	assert(badAll, "every bad call raised")
	assert(ui.remove("draw_test"), "remove the HUD")
	script.log("info", "PASS ui_draw_test")
end)
