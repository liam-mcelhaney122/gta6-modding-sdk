--!strict
-- Type stub of the host module @gta6/draw (sdk/luau/host/g6_luau.cpp, kDrawLib). The host never loads this file;
-- sdk/luau/analyze.cmake gives it to luau-analyze in place of the C functions. Contract: gta6mod.h "Draw layer"
-- (API 0.7), sdk/docs/draw_python_luau.md.
--
-- Boxes, text and images drawn BY THE GAME on a 1920 x 1080 canvas, (0, 0) top-left, y down. What a script draws
-- lasts one frame: draw it again every tick. Colours are numbers 0xRRGGBBAA (0xFF0000FF = opaque red; alpha 0 draws
-- nothing). Drawing calls return true when the game will draw it; draw.status() says why not.

-- How text looks; every field is optional: size 32 (line height, canvas units), font "Segoe UI", bold false,
-- italic false, shadow false (a dark drop shadow), align "left" (what x means: "left", "center" or "right"),
-- weight 0 (100..900 overrides bold).
export type Style = {
	size: number?,
	font: string?,
	bold: boolean?,
	italic: boolean?,
	shadow: boolean?,
	align: string?,
	weight: number?,
}

-- rotation: degrees clockwise about the centre; u0, v0, u1, v1: the part of the image (0..1); tint: a colour
-- multiplied with the image (default white).
export type ImageOptions = {
	rotation: number?,
	tint: number?,
	u0: number?,
	v0: number?,
	u1: number?,
	v1: number?,
}

export type Screen = {
	width: number, -- the canvas: always 1920 x 1080
	height: number,
	pixelWidth: number, -- the game's real resolution
	pixelHeight: number,
	itemsLeft: number, -- draw-list entries this plugin may still draw this frame
	frame: number,
}

local draw = {}

draw.white = 0xFFFFFFFF
draw.black = 0x000000FF
draw.red = 0xE03232FF
draw.green = 0x50C85AFF
draw.blue = 0x4682E6FF
draw.yellow = 0xF0C850FF
draw.grey = 0x969696FF
draw.transparent = 0x00000000

-- True when the game will draw what you ask (the runtime's draw layer is running).
function draw.available(): boolean
	error("type stub")
end

-- Why the last drawing call returned false, in words ("ok" when it did not).
function draw.status(): string
	error("type stub")
end

function draw.rect(x: number, y: number, w: number, h: number, color: number): boolean
	error("type stub")
end

-- A rectangle outline `thickness` units wide (four rects).
function draw.outline(x: number, y: number, w: number, h: number, thickness: number, color: number): boolean
	error("type stub")
end

-- UTF-8 text; "\n" starts a new line. x is set by style.align, y is the top. color defaults to white.
function draw.text(text: string, x: number, y: number, color: number?, style: Style?): boolean
	error("type stub")
end

-- The size draw.text would cover, canvas units ((0, 0) when it cannot be measured).
function draw.textSize(text: string, style: Style?): (number, number)
	error("type stub")
end

-- An image from 8-bit RGBA pixels (a string or buffer of R, G, B, A bytes, rows top to bottom; stride = bytes per
-- row, default w * 4). Returns its id, or nil (draw.status() says why). Kept until draw.destroyImage.
function draw.createImage(w: number, h: number, pixels: string | buffer, stride: number?): number?
	error("type stub")
end

-- Draw image `id` with its top-left corner at (x, y), stretched to w x h canvas units.
function draw.image(id: number, x: number, y: number, w: number, h: number, tint: number?): boolean
	error("type stub")
end

-- Rotated and/or a part of the image.
function draw.imageEx(id: number, x: number, y: number, w: number, h: number, options: ImageOptions?): boolean
	error("type stub")
end

function draw.destroyImage(id: number): boolean
	error("type stub")
end

-- Draw order for what this script draws next in this tick: 0..11 (the game's SET_SCRIPT_GFX_DRAW_ORDER values);
-- -1 = the game's order. Which values put it above the HUD is not measured yet.
function draw.layer(n: number): boolean
	error("type stub")
end

function draw.screen(): Screen
	error("type stub")
end

-- 0xRRGGBBAA from 0..255 channels (a defaults to 255).
function draw.rgba(r: number, g: number, b: number, a: number?): number
	error("type stub")
end

-- From 0xRRGGBB, e.g. draw.hex(0xE5B53A).
function draw.hex(rgb: number, alpha: number?): number
	error("type stub")
end

function draw.withAlpha(color: number, alpha: number): number
	error("type stub")
end

return draw
