--!strict
-- hud_gauge: a tachometer drawn with ui.draw (sdk/docs/ui_draw.md) in the lower right corner, also while the menu
-- is hidden. Twin of sdk/examples/python/hud_gauge.py (same calls, same mock transcript: sdk/tests/ui/hud_gauge.ui.txt).
--
-- The needle follows a MOCK value: a script steps rpm through a fixed list every 250 ms of game time. A real mod reads
-- the engine speed in a script tick (natives) and stores it for the frame function, which must not call natives.
-- Geometry: sdk/examples/manual_transmission/gauges (a 200-unit dial, 0 degrees up, clockwise, sweep -135..+135),
-- scaled to the screen height. ui.draw takes radians with 0 pointing right and clockwise growth (y is down), so a
-- gauge angle of deg (0 = up) is math.rad(deg) - math.pi / 2.
--
-- Offline: g6_luau_runner sdk\luau\lib sdk\luau\examples\hud_gauge\init.luau 1000 --ui-menu 0@0 --expect-clean
--   --expect-ui-log sdk\tests\ui\hud_gauge.ui.txt

local game = require("@gta6/game")
local ui = require("@gta6/ui")
local draw = ui.draw

local m = game.mod("hud_gauge")

local MAX_RPM, REDLINE = 9000, 7500
local SWEEP0, SWEEP1 = -135.0, 135.0
local ACCENT = draw.rgba(255, 59, 48)
local FACE = { 0.043, 0.055, 0.078, 0.78 }
local NEEDLE = { { 100, 18 }, { 102.6, 100 }, { 102.6, 114 }, { 97.4, 114 }, { 97.4, 100 } } -- gauges.js needleSvg, pointing up
local MOCK_RPM = { 800, 2600, 5200, 7800, 6100, 3000 } -- the mock value, one step per 250 ms
local MOCK_GEAR = { "N", "1", "2", "3", "3", "2" }

local view = { rpm = 0.0, gear = "N", step = 0 }

m.every(250, function()
	local i = view.step % #MOCK_RPM + 1
	view.rpm = MOCK_RPM[i]
	view.gear = MOCK_GEAR[i]
	view.step += 1
end)

-- rpm -> screen angle in radians (ui.draw's convention)
local function gaugeAngle(rpm: number): number
	local t = math.clamp(rpm / MAX_RPM, 0, 1)
	return math.rad(SWEEP0 + t * (SWEEP1 - SWEEP0)) - math.pi / 2
end

ui.hud("hud_gauge", function(frame)
	local u = 1.5 * frame.height / 1080.0 -- pixels per gauge unit (the dial is 200 units wide)
	local cx, cy = frame.width - 110 * u, frame.height - 110 * u
	local function atX(x: number): number
		return cx + (x - 100) * u
	end
	local function atY(y: number): number
		return cy + (y - 100) * u
	end
	local function polar(r: number, a: number): (number, number)
		return cx + r * u * math.cos(a), cy + r * u * math.sin(a)
	end

	draw.circleFilled(cx, cy, 98 * u, FACE)
	draw.circle(cx, cy, 97 * u, { 1, 1, 1, 0.22 }, { thickness = 1.5 * u })
	draw.ringFilled(cx, cy, 91 * u, 94 * u, gaugeAngle(REDLINE), gaugeAngle(MAX_RPM), ACCENT)
	for v = 0, MAX_RPM, 250 do
		local a = gaugeAngle(v)
		local major = v % 1000 == 0
		local x0, y0 = polar(89, a)
		local x1, y1 = polar(if major then 77 else 84, a)
		draw.line(x0, y0, x1, y1, if major then draw.WHITE else { 1, 1, 1, 0.6 }, if major then 2 * u else u)
		if major then
			local lx, ly = polar(64, a)
			draw.text(lx, ly, tostring(v // 1000), { size = 12 * u, align = "center", valign = "middle" })
		end
	end
	draw.text(atX(100), atY(76), "x1000 r/min", { color = { 1, 1, 1, 0.65 }, size = 7.5 * u, align = "center", valign = "middle" })
	local shift = view.rpm >= REDLINE
	draw.circleFilled(atX(100), atY(50), 5 * u, if shift then ACCENT else draw.rgba(255, 59, 48, 46))
	draw.rectFilled(atX(86), atY(110), atX(114), atY(142), { 0, 0, 0, 0.45 }, { rounding = 4 * u })
	draw.rect(atX(86), atY(110), atX(114), atY(142), { 1, 1, 1, 0.5 }, { rounding = 4 * u, thickness = 1.5 * u })
	draw.text(atX(100), atY(126.5), view.gear, { size = 24 * u, align = "center", valign = "middle" })
	local a = gaugeAngle(view.rpm) + math.pi / 2 -- rotation of the up-pointing needle
	local c, s = math.cos(a), math.sin(a)
	local pts = {}
	for i, p in NEEDLE do
		local x, y = p[1] - 100, p[2] - 100
		pts[i] = { cx + (x * c - y * s) * u, cy + (x * s + y * c) * u }
	end
	draw.convexPolyFilled(pts, ACCENT)
	draw.circleFilled(cx, cy, 6 * u, FACE)
	draw.circle(cx, cy, 6 * u, ACCENT, { thickness = 2.5 * u })
end)
