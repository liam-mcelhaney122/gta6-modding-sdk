--!strict
-- @gta6/menu: a game-style mod menu drawn by the game itself (@gta6/draw), driven by keyboard or pad (@gta6/input
-- actions). A port of the C++ gta6mod/menu.hpp (Python: gta6mod.menu): same controls, key repeat, layout and
-- colours, so on the mock it draws the same transcript line for line. Docs: sdk/docs/draw_python_luau.md.
--
--   local game = require("@gta6/game")
--   local m = game.mod("trainer")
--   local menu = m.menu("My Trainer")        -- (or require("@gta6/menu").new(title)); keys released when the mod stops
--   local god, speed, weather = false, 1.0, 1
--
--   m.loop(function()                         -- every tick
--       if not menu.begin() then return end   -- false while the menu is closed (F4 or RB + D-pad left opens it)
--       god = menu.toggle("God mode", god, "You take no damage")
--       if menu.button("Heal") then heal() end
--       speed = menu.slider("Speed", speed, 0.5, 3.0, 0.25)
--       weather = menu.choice("Weather", weather, { "Sunny", "Rain", "Fog" })   -- 1-based index
--       if menu.submenu("Vehicles") then      -- true while that page is the one shown
--           if menu.button("Spawn a car") then spawn() end
--           menu.endSubmenu()                 -- only after a submenu() that returned true
--       end
--       menu.endMenu()                        -- draws the menu (C++/Python: end())
--   end)
--
-- Value rows return the new value (toggle, slider, choice); button returns true on the tick it is chosen.
-- Controls (defaults; players can rebind them in gta6mod_input.ini under "menu.<title as a slug>.open|up|down|left|
-- right|select|back"): open/close F4 or RB + D-pad left; up/down arrows, Num8/Num2, D-pad; change Left/Right,
-- Num4/Num6, D-pad; select Enter, Num5, A; back Backspace, Num0, B. While the menu is open those keys are held back
-- from the game (claims; needs LarpCity's input page, else the game sees them too).

local draw = require("@gta6/draw")
local input = require("@gta6/input")

export type Style = {
	x: number, -- top-left corner on the 1920 x 1080 canvas
	y: number,
	width: number,
	visibleRows: number, -- rows shown at once; the list scrolls past that
	accent: number, -- header bar (colours are 0xRRGGBBAA)
	background: number,
	highlight: number,
	text: number,
	selectedText: number,
	dimText: number,
	font: string?, -- nil = Segoe UI
}

export type Menu = {
	title: string,
	style: Style,
	begin: () -> boolean,
	button: (label: string, description: string?) -> boolean,
	toggle: (label: string, value: boolean, description: string?) -> boolean,
	slider: (label: string, value: number, min: number, max: number, step: number?, format: string?, description: string?) -> number,
	choice: (label: string, index: number, options: { string }, description: string?) -> number,
	info: (label: string, value: string | number) -> (),
	submenu: (label: string, description: string?) -> boolean,
	endSubmenu: () -> (),
	endMenu: () -> (),
	isOpen: () -> boolean,
	setOpen: (open: boolean) -> (),
	release: () -> (),
}

type Row = { label: string, value: string, description: string, mark: number }

local menu = {}

-- Layout constants (canvas units) and key repeat, as menu.hpp.
menu.HEADER_H, menu.SUBTITLE_H, menu.ROW_H, menu.PAD, menu.FOOTER_H = 84, 38, 42, 16, 40
menu.REPEAT_DELAY_MS, menu.REPEAT_EVERY_MS = 400, 90

local OPEN, UP, DOWN, LEFT, RIGHT, SELECT, BACK = 1, 2, 3, 4, 5, 6, 7
local NAMES = { "open", "up", "down", "left", "right", "select", "back" }
local BINDS = {
	"KEY_F4, PAD_RB+PAD_LEFT",
	"KEY_UP, KEY_NUM8, PAD_UP, PAD_LS_UP>0.60",
	"KEY_DOWN, KEY_NUM2, PAD_DOWN, PAD_LS_DOWN>0.60",
	"KEY_LEFT, KEY_NUM4, PAD_LEFT, PAD_LS_LEFT>0.60",
	"KEY_RIGHT, KEY_NUM6, PAD_RIGHT, PAD_LS_RIGHT>0.60",
	"KEY_ENTER, KEY_NUM5, PAD_A",
	"KEY_BACKSPACE, KEY_NUM0, PAD_B",
}
local NONE, FIRST, REPEAT = 0, 1, 2
local MARK_NONE, MARK_ON, MARK_OFF = 0, 1, 2

-- As menu.hpp: ASCII letters and digits lower-cased, every other run of bytes one "_", at most 40 bytes.
function menu.slug(s: string): string
	local o: { string } = {}
	for i = 1, #s do
		local b = string.byte(s, i)
		if (b >= 48 and b <= 57) or (b >= 65 and b <= 90) or (b >= 97 and b <= 122) then
			table.insert(o, string.lower(string.char(b)))
		elseif #o > 0 and o[#o] ~= "_" then
			table.insert(o, "_")
		end
	end
	while #o > 0 and o[#o] == "_" do
		table.remove(o)
	end
	if #o == 0 then
		return "menu"
	end
	return string.sub(table.concat(o), 1, 40)
end

function menu.defaultStyle(): Style
	return {
		x = 80,
		y = 80,
		width = 480,
		visibleRows = 10,
		accent = draw.hex(0x2F6FB0),
		background = draw.rgba(10, 10, 14, 190),
		highlight = draw.rgba(240, 240, 240, 235),
		text = draw.white,
		selectedText = draw.rgba(20, 20, 24),
		dimText = draw.rgba(200, 200, 200),
		font = nil,
	}
end

local function arrows(v: string): string
	return "< " .. v .. " >"
end

local function isWhole(v: number): boolean
	return math.floor(v) == v
end

local function clamp(v: number, lo: number, hi: number): number
	return math.min(math.max(v, lo), hi)
end

-- A menu titled `title`. `style` may set any Style field; the rest keep their defaults. Registers the seven menu
-- actions; call release() when done (game.mod's m.menu does it when the mod stops).
function menu.new(title: string, style: { [string]: any }?): Menu
	local st = menu.defaultStyle()
	if style then
		for k, v in style do
			(st :: any)[k] = v
		end
	end
	local self = { title = title, style = st } :: Menu

	local inputOk = input.available()
	local act = { 0, 0, 0, 0, 0, 0, 0 }
	local nextRepeat = { 0, 0, 0, 0, 0, 0, 0 }
	local open = false
	local path: { string } = {} -- open pages below the main page
	local sels: { number } = { 1 } -- selected row per open page (main first), 1-based
	local building: { string } = {} -- the page the rows being added belong to
	local rows: { Row } = {} -- rows of the shown page, this tick
	local count, lastCount, top, step = 0, 0, 1, 0
	local accept, back = false, false
	local pendingOpen: string? = nil

	if inputOk then
		local prefix = "menu." .. menu.slug(title)
		for i = 1, 7 do
			local name = prefix .. "." .. NAMES[i]
			local ok, id = pcall(input.register, name, "digital", BINDS[i], title .. " menu: " .. NAMES[i])
			act[i] = if ok then id :: number else (input.find(name) or 0)
		end
	end

	local function pressed(which: number): number
		local a = act[which]
		if not inputOk or a == 0 then
			return NONE
		end
		local ok, isPressed, justPressed, _, _, heldMs = pcall(input.state, a)
		if not ok then
			return NONE
		end
		if justPressed then
			nextRepeat[which] = menu.REPEAT_DELAY_MS
			return FIRST
		end
		if not isPressed or which == OPEN or which == SELECT or which == BACK then
			return NONE
		end
		if (heldMs :: number) >= nextRepeat[which] then
			nextRepeat[which] = (heldMs :: number) + menu.REPEAT_EVERY_MS
			return REPEAT
		end
		return NONE
	end

	local function claim(on: boolean)
		if not inputOk then
			return
		end
		for i = UP, 7 do
			if act[i] ~= 0 then
				input.claim(act[i], on)
			end
		end
	end

	local function onShownPage(): boolean
		if #building ~= #path then
			return false
		end
		for i = 1, #path do
			if building[i] ~= path[i] then
				return false
			end
		end
		return true
	end

	local function pathStartsWith(p: { string }): boolean
		if #p > #path then
			return false
		end
		for i = 1, #p do
			if p[i] ~= path[i] then
				return false
			end
		end
		return true
	end

	-- Adds a row when it belongs to the shown page. Returns whether it does.
	local function add(label: string, value: string, description: string?, mark: number?): boolean
		if not open or not onShownPage() then
			return false
		end
		table.insert(rows, { label = label, value = value, description = description or "", mark = mark or MARK_NONE })
		count += 1
		return true
	end

	local function isSelected(): boolean
		return #sels > 0 and count == sels[#sels]
	end

	function self.isOpen(): boolean
		return open
	end

	function self.setOpen(on: boolean)
		if on == open then
			return
		end
		open = on
		claim(on)
		if on then
			path = {}
			sels = { 1 }
			top = 1
			lastCount = 0
		end
	end

	-- Gives the menu's keys back (claims off) and unregisters its actions. The menu does nothing afterwards.
	function self.release()
		if inputOk then
			claim(false)
			for i = 1, 7 do
				if act[i] ~= 0 then
					input.unregister(act[i])
				end
				act[i] = 0
			end
		end
		inputOk = false
	end

	-- Reads the controls. Returns true while the menu is open: then add rows and call endMenu().
	function self.begin(): boolean
		rows = {}
		building = {}
		count = 0
		accept, back = false, false
		step = 0
		pendingOpen = nil
		if not inputOk then
			return open
		end
		if pressed(OPEN) == FIRST then
			self.setOpen(not open)
			return false -- the menu shows from the next tick on, so the opening keys do nothing else
		end
		if not open then
			return false
		end
		if #sels == 0 then
			sels = { 1 }
		end
		local n = lastCount
		if n > 0 then
			if pressed(UP) ~= NONE then
				local sel = sels[#sels]
				sels[#sels] = if sel <= 1 then n else sel - 1
			end
			if pressed(DOWN) ~= NONE then
				local sel = sels[#sels]
				sels[#sels] = if sel >= n then 1 else sel + 1
			end
		end
		if pressed(LEFT) ~= NONE then
			step = -1
		end
		if pressed(RIGHT) ~= NONE then
			step = 1
		end
		accept = pressed(SELECT) == FIRST
		back = pressed(BACK) == FIRST
		return true
	end

	-- A row that does something when selected. True on the tick it is chosen.
	function self.button(label: string, description: string?): boolean
		if not add(label, "", description) then
			return false
		end
		return isSelected() and accept
	end

	-- On / Off. Select, Left or Right flips it. Returns the new value.
	function self.toggle(label: string, value: boolean, description: string?): boolean
		if not add(label, if value then "On" else "Off", description, if value then MARK_ON else MARK_OFF) then
			return value
		end
		if not isSelected() or not (accept or step ~= 0) then
			return value
		end
		local v = not value
		rows[#rows].value = if v then "On" else "Off"
		rows[#rows].mark = if v then MARK_ON else MARK_OFF
		return v
	end

	-- A number changed with Left / Right by `step` (default 1), kept in [min, max]. Returns the new value. Shown
	-- with `format` (string.format style, default "%.2f"); with no format and all whole numbers, as a whole number.
	function self.slider(label: string, value: number, min: number, max: number, by: number?, format: string?, description: string?): number
		local stepBy = by or 1
		local fmt = format or (if isWhole(value) and isWhole(min) and isWhole(max) and isWhole(stepBy) then "%d" else "%.2f")
		if not add(label, arrows(string.format(fmt, value)), description) then
			return value
		end
		if not isSelected() or step == 0 then
			return value
		end
		local lo, hi = math.min(min, max), math.max(min, max)
		local v = clamp(value + step * stepBy, lo, hi)
		rows[#rows].value = arrows(string.format(fmt, v))
		return v
	end

	-- One of several options; Left / Right cycles. `index` is 1-based. Returns the new index.
	function self.choice(label: string, index: number, options: { string }, description: string?): number
		local n = #options
		if n == 0 then
			return index
		end
		index = clamp(index, 1, n)
		if not add(label, arrows(options[index]), description) then
			return index
		end
		if not isSelected() or step == 0 then
			return index
		end
		index = (index - 1 + step + n) % n + 1
		rows[#rows].value = arrows(options[index])
		return index
	end

	-- A row showing a value; selecting it does nothing.
	function self.info(label: string, value: string | number)
		add(label, tostring(value), nil)
	end

	-- A row that opens a page. Returns true while that page is the one shown: add its rows, then call endSubmenu().
	function self.submenu(label: string, description: string?): boolean
		if add(label, ">", description) and isSelected() and accept then
			pendingOpen = label
		end
		table.insert(building, label)
		if pathStartsWith(building) then
			return true
		end
		table.remove(building)
		return false
	end

	function self.endSubmenu()
		if #building > 0 then
			table.remove(building)
		end
	end

	local function render()
		local s = self.style
		local x, w, y = s.x, s.width, s.y
		local titleStyle = { size = 44, font = s.font, bold = true, shadow = true, align = "center" }
		local small = { size = 24, font = s.font, bold = true }
		local smallRight = { size = 24, font = s.font, bold = true, align = "right" }
		local row = { size = 27, font = s.font }
		local rowRight = { size = 27, font = s.font, align = "right" }

		draw.rect(x, y, w, menu.HEADER_H, s.accent)
		draw.text(self.title, x + w / 2, y + (menu.HEADER_H - 54) / 2, s.text, titleStyle)
		y += menu.HEADER_H

		draw.rect(x, y, w, menu.SUBTITLE_H, draw.rgba(0, 0, 0, 225))
		local page = if #path == 0 then "MAIN" else string.upper(path[#path])
		draw.text(page, x + menu.PAD, y + 5, s.dimText, small)
		local sel = sels[#sels]
		if count > 0 then
			draw.text(string.format("%d / %d", sel, count), x + w - menu.PAD, y + 5, s.dimText, smallRight)
		end
		y += menu.SUBTITLE_H

		local vis = math.max(1, s.visibleRows)
		if sel < top then
			top = sel
		end
		if sel >= top + vis then
			top = sel - vis + 1
		end
		top = clamp(top, 1, math.max(1, count - vis + 1))
		local last = math.min(count, top + vis - 1)
		draw.rect(x, y, w, menu.ROW_H * math.max(1, last - top + 1), s.background)
		if count == 0 then
			draw.text("(empty)", x + menu.PAD, y + 6, s.dimText, row)
		end
		for i = top, last do
			local r = rows[i]
			local selected = i == sel
			if selected then
				draw.rect(x, y, w, menu.ROW_H, s.highlight)
			end
			local tc = if selected then s.selectedText else s.text
			draw.text(r.label, x + menu.PAD, y + 6, tc, row)
			if r.value ~= "" then
				local vc = tc
				if r.mark == MARK_ON then
					vc = if selected then draw.rgba(30, 140, 60) else draw.green
				elseif r.mark == MARK_OFF then
					vc = if selected then draw.rgba(160, 40, 40) else draw.rgba(230, 90, 90)
				end
				draw.text(r.value, x + w - menu.PAD, y + 6, vc, rowRight)
			end
			y += menu.ROW_H
		end
		if count > vis then -- scroll hint
			draw.rect(x, y, w, 26, draw.rgba(0, 0, 0, 225))
			local hint = if top > 1 and last < count then "\u{25B2}  \u{25BC}" elseif top > 1 then "\u{25B2}" else "\u{25BC}"
			draw.text(hint, x + w / 2, y + 2, s.dimText, { size = 20, font = s.font, bold = true, align = "center" })
			y += 26
		end
		if count > 0 and rows[sel].description ~= "" then
			y += 6
			draw.rect(x, y, w, menu.FOOTER_H, draw.rgba(0, 0, 0, 200))
			draw.text(rows[sel].description, x + menu.PAD, y + 7, s.text, { size = 24, font = s.font })
		end
	end

	-- Navigation and drawing. Call once after the rows (only when begin() returned true).
	function self.endMenu()
		if not open then
			return
		end
		lastCount = count
		if count > 0 then
			sels[#sels] = clamp(sels[#sels], 1, count)
		end
		render()
		if pendingOpen ~= nil then
			table.insert(path, pendingOpen)
			table.insert(sels, 1)
			lastCount = 0
			top = 1
		elseif back then
			if #path == 0 then
				self.setOpen(false)
			else
				table.remove(path)
				table.remove(sels)
				lastCount = 0
				top = 1
			end
		end
	end

	return self
end

return table.freeze(menu)
