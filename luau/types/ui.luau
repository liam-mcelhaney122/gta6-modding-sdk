--!strict
-- Type stub of the host module @gta6/ui (sdk/luau/host/g6_luau.cpp, kUiLib), the Luau face of the g6_ui_api
-- C ABI (sdk/include/gta6mod/gta6mod.h, "UI layer"). The host never loads this file; sdk/luau/analyze.cmake
-- gives it to luau-analyze in place of the C functions. Keep it in step with kUiLib.
--
-- Model: ui.onFrame registers a function the host calls once per drawn frame while the in-game menu is open
-- (Insert), or always with { always = true }. Widget functions work only inside such a function (elsewhere
-- they raise an error). In-game the frame function runs on the render thread: natives fail there and
-- script.wait is an error; keep state in locals your scripts read, or use ui.defer(fn) to run fn on the
-- next script tick. Offline (g6_luau_runner) the mock UI records every call; --ui-click / --ui-set drive it.

local ui = {}

export type Frame = {
	menuOpen: boolean, -- the menu is shown and has the mouse and keyboard
	width: number, -- back buffer size in pixels
	height: number,
	dt: number, -- seconds since the previous frame
	frame: number, -- frame counter
}

export type FrameOptions = {
	always: boolean?, -- also while the menu is hidden (a HUD); it gets no input then
}

export type WindowOptions = {
	x: number?, -- position and size on first use (both of a pair are needed)
	y: number?,
	width: number?,
	height: number?,
	closable: boolean?, -- show a close button; the second result of window/beginWindow turns false when clicked
	noTitleBar: boolean?,
	noResize: boolean?,
	noMove: boolean?,
	noCollapse: boolean?,
	autoResize: boolean?,
	noBackground: boolean?,
	noInputs: boolean?,
}

export type Color = { number } -- { r, g, b [, a] }, each 0..1

export type PlotOptions = {
	overlay: string?,
	min: number?, -- min >= max (the default): automatic scale
	max: number?,
	width: number?,
	height: number?,
}

-- Registers fn for every drawn frame. False when the host has no in-game UI (overlay off, older runtime).
-- Errors if a frame with this name is registered. A frame function that fails 10 times in a row is removed.
function ui.onFrame(name: string, fn: (frame: Frame) -> (), opts: FrameOptions?): boolean
	error("type stub")
end

-- ui.onFrame(name, fn, { always = true }): a HUD, drawn while the menu is hidden too (it gets no input).
function ui.hud(name: string, fn: (frame: Frame) -> ()): boolean
	error("type stub")
end

-- Unregisters the frame `name`. True if it was registered.
function ui.remove(name: string): boolean
	error("type stub")
end

-- True when the host has a UI layer (it may still be switched off: see ui.onFrame's result).
function ui.available(): boolean
	error("type stub")
end

-- Runs fn as a one-shot script on the next tick, where natives work and fn may wait.
function ui.defer(fn: () -> ()): ()
	error("type stub")
end

-- A window: fn draws its contents when they are visible. Returns (drawn, open).
function ui.window(title: string, fn: () -> (), opts: WindowOptions?): (boolean, boolean)
	error("type stub")
end

-- The unscoped pair: call ui.endWindow() whatever beginWindow returned. Returns (drawn, open).
function ui.beginWindow(title: string, opts: WindowOptions?): (boolean, boolean)
	error("type stub")
end

function ui.endWindow(): ()
	error("type stub")
end

-- Position/size of the next window; always = true applies it every frame, otherwise only on first use.
function ui.setNextWindowPos(x: number, y: number, always: boolean?): ()
	error("type stub")
end

function ui.setNextWindowSize(width: number, height: number, always: boolean?): ()
	error("type stub")
end

-- The arguments through tostring, separated by spaces.
function ui.text(...: any): ()
	error("type stub")
end

function ui.textColored(color: Color, text: string): ()
	error("type stub")
end

-- True on the frame the button was clicked.
function ui.button(label: string): boolean
	error("type stub")
end

-- Returns (value, changed).
function ui.checkbox(label: string, value: boolean): (boolean, boolean)
	error("type stub")
end

-- 32-bit integers; returns (value, changed).
function ui.sliderInt(label: string, value: number, min: number, max: number): (number, boolean)
	error("type stub")
end

-- format: printf-style, default "%.3f"; returns (value, changed).
function ui.sliderFloat(label: string, value: number, min: number, max: number, format: string?): (number, boolean)
	error("type stub")
end

-- maxBytes (default 256, 1..65536) bounds the text; returns (text, changed).
function ui.inputText(label: string, text: string, maxBytes: number?): (string, boolean)
	error("type stub")
end

-- index is 1-based into items; returns (index, changed).
function ui.combo(label: string, index: number, items: { string }): (number, boolean)
	error("type stub")
end

function ui.separator(): ()
	error("type stub")
end

-- The next widget goes on the same line as the previous one.
function ui.sameLine(): ()
	error("type stub")
end

-- A collapsible tree node: fn draws its children while it is open. Returns open.
function ui.tree(label: string, fn: () -> ()): boolean
	error("type stub")
end

-- Unscoped: call ui.treePop() only when treeNode returned true.
function ui.treeNode(label: string): boolean
	error("type stub")
end

function ui.treePop(): ()
	error("type stub")
end

-- A tab bar: fn adds the tabs (ui.tab). Returns visible.
function ui.tabBar(id: string, fn: () -> ()): boolean
	error("type stub")
end

-- A tab inside ui.tabBar: fn draws its contents while it is selected. Returns selected.
function ui.tab(label: string, fn: () -> ()): boolean
	error("type stub")
end

-- Unscoped: endTabBar / endTabItem only when the begin returned true.
function ui.beginTabBar(id: string): boolean
	error("type stub")
end

function ui.endTabBar(): ()
	error("type stub")
end

function ui.beginTabItem(label: string): boolean
	error("type stub")
end

function ui.endTabItem(): ()
	error("type stub")
end

-- Returns (a new color table, changed). opts.noAlpha hides the alpha channel.
function ui.colorEdit(label: string, color: Color, opts: { noAlpha: boolean? }?): (Color, boolean)
	error("type stub")
end

function ui.plotLines(label: string, values: { number }, opts: PlotOptions?): ()
	error("type stub")
end

-- The game's mission objective line (natives, so call from a script, not a frame): SET(text) and PRINT(ms) now,
-- CLEAR after ms of game time (ms default 7500; ms < 0: no timeout, no clear); a later objective replaces the
-- pending clear. UNVERIFIED LIVE (G-087, G-120): static evidence only; the natives are observed, so the mod
-- needs allow_unverified in game.
function ui.objective(text: string, ms: number?): ()
	error("type stub")
end

-- _UILOG_CLEAR_CACHED_OBJECTIVE now; drops a pending timed clear.
function ui.clearObjective(): ()
	error("type stub")
end

-- _UILOG_IS_CACHED_OBJECTIVE_DISPLAYED (medium, findings/phase5/38 §3.1): true while the objective manager's display
-- flag is set and its cached text is not empty. PRINT sets the flag and the display time, a per-frame tick counts
-- the time down and clears the flag at zero, CLEAR empties the text and clears the flag; so it turns false when the
-- time given to ui.objective runs out. Whether the text is drawn while it is true is not established (G-087). A
-- native: call from a script, not a frame. Unverified live.
function ui.objectiveDisplayed(): boolean
	error("type stub")
end

-- The game's busy spinner (the "saving" indicator) with text; it stays until ui.busySpinnerOff(). _BUSYSPINNER_SET_TEXT
-- turns slot 8 of the loading-indicator manager on at once and copies at most 127 bytes (a UTF-8 sequence cut at the
-- end is dropped); a second call replaces the text (findings/phase5/43 §1). A native: call from a script, not a frame.
-- UNVERIFIED LIVE (G-087): whether and where it is drawn is not confirmed; observed (allow_unverified in game).
function ui.busySpinner(text: string): ()
	error("type stub")
end

-- BUSYSPINNER_OFF: clears slot 8. Unverified live.
function ui.busySpinnerOff(): ()
	error("type stub")
end

-- BUSYSPINNER_IS_ON: slot 8's bit. Unverified live.
function ui.busySpinnerIsOn(): boolean
	error("type stub")
end

-- ui.draw: HUD drawing over g6_ui_draw_api (sdk/docs/ui_draw.md). Pixels of the back buffer (frame.width x
-- frame.height), origin top-left, y down. Angles in radians: 0 points right, a growing angle turns clockwise on screen
-- (pi/2 points down). Colors: draw.rgba(r, g, b [, a]) (bytes) or { r, g, b [, a] } floats 0..1. Each frame function
-- starts on the "background" layer (under the menu windows). Calls work only inside ui.onFrame / ui.hud (elsewhere
-- they return false, logged once); bad numbers (NaN, out of range) raise. Each returns true when drawn.
export type DrawColor = number | { number }
export type Point = { number } -- { x, y }
export type Viewport = {
	width: number,
	height: number,
	dpiScale: number, -- the game window's DPI / 96
	fontSize: number, -- the overlay font's size in pixels (text size 0)
	frame: number,
}
export type LineOptions = { thickness: number?, segments: number? }
export type PolylineOptions = { thickness: number?, closed: boolean? }
export type RectOptions = { rounding: number?, thickness: number? }
export type TextOptions = {
	color: DrawColor?, -- default white
	size: number?, -- pixels; 0 (default) = the font size
	align: string?, -- "left" (default) | "center" | "right"
	valign: string?, -- "top" (default) | "middle" | "bottom"
}

local draw = {}
draw.WHITE = 0xFFFFFFFF
draw.BLACK = 0xFF000000

-- True when the host can draw (a runtime of UI ABI 1.1 with the overlay).
function draw.available(): boolean
	error("type stub")
end

-- A packed color from bytes 0..255 (a defaults to 255).
function draw.rgba(r: number, g: number, b: number, a: number?): number
	error("type stub")
end

-- The drawing space as of the last frame, or nil before the first one. Anywhere.
function draw.viewport(): Viewport?
	error("type stub")
end

-- (width, height) of text at size (0 = font size); lines split at "
". (0, 0) before the first frame. Anywhere.
function draw.textSize(text: string, size: number?): (number, number)
	error("type stub")
end

-- "background" or "foreground" (over the menu windows).
function draw.setLayer(layer: string): boolean
	error("type stub")
end

-- Clip what follows to the rectangle (intersected with the current clip); pop it in the same frame function.
function draw.pushClipRect(x0: number, y0: number, x1: number, y1: number): boolean
	error("type stub")
end

function draw.popClipRect(): boolean
	error("type stub")
end

function draw.line(x0: number, y0: number, x1: number, y1: number, color: DrawColor, thickness: number?): boolean
	error("type stub")
end

-- 2..4096 points; opts.closed joins the last point to the first.
function draw.polyline(points: { Point }, color: DrawColor, opts: PolylineOptions?): boolean
	error("type stub")
end

-- 3..4096 points of a CONVEX polygon (split concave shapes into convex parts).
function draw.convexPolyFilled(points: { Point }, color: DrawColor): boolean
	error("type stub")
end

-- segments 0 (default) = automatic, else 3..512.
function draw.circle(cx: number, cy: number, radius: number, color: DrawColor, opts: LineOptions?): boolean
	error("type stub")
end

function draw.circleFilled(cx: number, cy: number, radius: number, color: DrawColor, opts: { segments: number? }?): boolean
	error("type stub")
end

-- The circle line from a0 to a1 (clockwise when a1 > a0; at most a full turn).
function draw.arc(cx: number, cy: number, radius: number, a0: number, a1: number, color: DrawColor, opts: LineOptions?): boolean
	error("type stub")
end

-- The filled ring sector between rInner (0 = a pie slice) and rOuter, from a0 to a1.
function draw.ringFilled(
	cx: number,
	cy: number,
	rInner: number,
	rOuter: number,
	a0: number,
	a1: number,
	color: DrawColor,
	opts: { segments: number? }?
): boolean
	error("type stub")
end

function draw.rect(x0: number, y0: number, x1: number, y1: number, color: DrawColor, opts: RectOptions?): boolean
	error("type stub")
end

function draw.rectFilled(x0: number, y0: number, x1: number, y1: number, color: DrawColor, opts: { rounding: number? }?): boolean
	error("type stub")
end

-- text with its anchor at (x, y); align/valign say which point of the text block that is (each line aligned on its own).
function draw.text(x: number, y: number, text: string, opts: TextOptions?): boolean
	error("type stub")
end

ui.draw = draw

-- ---------------------------------------------------------------- the game's own UI apps (API 0.10, sdk/docs/ui_apps.md)
-- An app or state is a joaat hash or a name (hashed by the host). Reads work anywhere (no natives). appLaunch /
-- appClose: from a script only; in game only with [runtime] mode=full and [ui_apps] calls=1. @gta6/phone turns the
-- reads into opened / closed / screen events.
export type AppId = number | string
export type AppInfo = {
	app: number,
	bound: boolean,
	registered: boolean,
	active: boolean, -- the game's IsActive: appInfo("cellphone").active is true while the phone is open
	running: boolean,
	state: number, -- top of the app's flow-state stack; the app id when the stack is empty; 0 = unknown
	stackDepth: number,
	flags: number,
	blocker: number,
	phase: number,
	why: string, -- "ok" | "unbound" | "no_registry" | "not_registered" | "bad_registry" | "unknown_layout" | "bad_app"
}

function ui.appsAvailable(): boolean
	error("type stub")
end

-- 1 = reads bound, 2 = launch allowed now, 4 = close allowed now.
function ui.appCaps(): number
	error("type stub")
end

function ui.appInfo(app: AppId): AppInfo
	error("type stub")
end

function ui.appIsActive(app: AppId): boolean
	error("type stub")
end

function ui.appIsRunning(app: AppId): boolean
	error("type stub")
end

function ui.appState(app: AppId): number
	error("type stub")
end

-- Registered app ids, ascending.
function ui.appList(): { number }
	error("type stub")
end

-- Launch at a flow entry point (nil / 0 = the app's default). Returns ok, status, the game's answer (0 launched,
-- 3 not found, 1 queued from a thread that does not own the registry).
function ui.appLaunch(app: AppId, entry: AppId?): (boolean, string, number)
	error("type stub")
end

-- The game's close message with flag 0; a true / non-zero flag is refused (its meaning is unknown).
function ui.appClose(app: AppId, flag: (boolean | number)?): (boolean, string)
	error("type stub")
end

return ui
