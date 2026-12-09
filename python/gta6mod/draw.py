"""gta6mod.draw: boxes, text and images drawn BY THE GAME (its script draw list), so they are part of the game's
picture. Python side of the draw layer (gta6mod.h "Draw layer", API 0.7; C++: gta6mod/draw.hpp, same names and
defaults; docs: sdk/docs/draw_python_luau.md).

    from gta6mod import draw
    from gta6mod.game import Mod

    m = Mod("hud")

    @m.loop
    def hud():                                                    # runs every tick: what you draw lasts one frame
        draw.rect(100, 100, 400, 60, draw.Color(0, 0, 0, 160))   # dark see-through box
        draw.text("Hello from my mod", 120, 112)                  # white, Segoe UI, 32 units high
        draw.text("Speed: 120 km/h", 120, 180, draw.yellow, size=40, bold=True, shadow=True)

The canvas is 1920 x 1080 units, (0, 0) top-left, y down, whatever the game's resolution. A rectangle is its top-left
corner and its size. Colours are ``Color(r, g, b, a=255)`` (0..255 each), an ``(r, g, b[, a])`` tuple or an int
0xRRGGBBAA. Every drawing function returns True when the game will draw it; ``draw.status()`` says why not
(a g6_status number; ``status_text()`` in words). Draw only from a script tick (``Mod.loop``, a script): never from a
``gta6mod.ui`` frame function.

Backends (``backend.draw``):
  ``PyDraw``  pure Python (``draw_engine.py``), used by ``MockBackend``. Same rules and transcript format as the C mock,
              but text sizes are estimates (no font rasteriser), so text positions differ from the C mock.
  ``CDraw``   ctypes over the C table ``g6_draw_api``: ``CAbiBackend`` (gta6mod_mock.dll or the runtime) and
              ``EmbeddedBackend`` (in game, through ``_g6.draw_api()``).
"""
from __future__ import annotations

import ctypes
import dataclasses
from dataclasses import dataclass
from typing import NamedTuple

from . import draw_engine as E

__all__ = ["Color", "TextStyle", "Size", "Screen", "Draw", "Image", "PyDraw", "CDraw",
           "white", "black", "red", "green", "blue", "yellow", "grey", "transparent",
           "available", "status", "status_text", "rect", "outline", "text", "text_size", "image", "layer", "screen",
           "CANVAS_W", "CANVAS_H", "CAP_RECT", "CAP_IMAGE", "CAP_TEXT"]

CANVAS_W, CANVAS_H = E.CANVAS_W, E.CANVAS_H
CAP_RECT, CAP_IMAGE, CAP_TEXT = E.CAP_RECT, E.CAP_IMAGE, E.CAP_TEXT
OK, INVALID_ARG, NOT_ON_SCRIPT_THREAD, NOT_IMPLEMENTED, INTERNAL = (E.OK, E.INVALID_ARG, E.NOT_ON_SCRIPT_THREAD,
                                                                    E.NOT_IMPLEMENTED, E.INTERNAL)
STATUS_TEXT = {0: "ok", 1: "invalid argument", 5: "not on script thread", 7: "online session (refused)",
               8: "not implemented", 100: "internal error (the frame's draw budget is used up, or the game refused)"}


# ------------------------------------------------------------------ colours
class Color(tuple):
    """A colour, 0..255 per channel. ``Color(255, 0, 0)`` is opaque red; the fourth value is the opacity
    (0 = invisible). ``Color.hex(0xE5B53A)`` builds one from 0xRRGGBB."""
    __slots__ = ()

    def __new__(cls, r: int = 255, g: int = 255, b: int = 255, a: int = 255) -> "Color":
        vals = (int(r), int(g), int(b), int(a))
        for v in vals:
            if not 0 <= v <= 255:
                raise ValueError(f"colour channels are 0..255, got {vals}")
        return super().__new__(cls, vals)

    @classmethod
    def hex(cls, rgb: int, alpha: int = 255) -> "Color":
        """From 0xRRGGBB, e.g. ``Color.hex(0xE5B53A)``."""
        rgb = int(rgb)
        return cls((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, alpha)

    r = property(lambda self: self[0])
    g = property(lambda self: self[1])
    b = property(lambda self: self[2])
    a = property(lambda self: self[3])

    def with_alpha(self, alpha: int) -> "Color":
        return Color(self[0], self[1], self[2], alpha)

    def rgba(self) -> int:
        """As 0xRRGGBBAA (the C ABI's form)."""
        return (self[0] << 24) | (self[1] << 16) | (self[2] << 8) | self[3]

    def __repr__(self) -> str:
        return f"Color({self[0]}, {self[1]}, {self[2]}, {self[3]})"


white = Color(255, 255, 255)
black = Color(0, 0, 0)
red = Color(224, 50, 50)
green = Color(80, 200, 90)
blue = Color(70, 130, 230)
yellow = Color(240, 200, 80)
grey = Color(150, 150, 150)
transparent = Color(0, 0, 0, 0)


def to_rgba(color) -> int:
    """Color, (r, g, b[, a]) or 0xRRGGBBAA -> 0xRRGGBBAA."""
    if isinstance(color, Color):
        return color.rgba()
    if isinstance(color, bool):
        raise TypeError("a colour is Color(r, g, b, a), an (r, g, b[, a]) tuple or an int 0xRRGGBBAA")
    if isinstance(color, int):
        if not 0 <= color <= 0xFFFFFFFF:
            raise ValueError(f"an int colour is 0xRRGGBBAA, got {color:#x}")
        return color
    if isinstance(color, (tuple, list)) and len(color) in (3, 4):
        return Color(*color).rgba()
    raise TypeError("a colour is Color(r, g, b, a), an (r, g, b[, a]) tuple or an int 0xRRGGBBAA")


# ------------------------------------------------------------------ text style, sizes
_ALIGN = {"left": E.TEXT_LEFT, "center": E.TEXT_CENTER, "right": E.TEXT_RIGHT}


@dataclass(frozen=True)
class TextStyle:
    """How text looks. Every field has a default; the drawing functions also take these as keywords
    (``draw.text("Hi", 100, 100, size=40, bold=True)``)."""
    size: float = 32.0          # line height in canvas units
    font: str | None = None     # any installed font family; None = "Segoe UI"
    bold: bool = False
    italic: bool = False
    shadow: bool = False        # a dark drop shadow (easier to read over the game)
    align: str = "left"         # what x means: "left" edge, "center" or "right" edge
    weight: int = 0             # 100..900 to override bold; 0 = 700 when bold, else 400

    def __post_init__(self) -> None:
        if self.align not in _ALIGN:
            raise ValueError(f'align is "left", "center" or "right", got {self.align!r}')

    def to_c(self) -> tuple[str | None, float, int, int]:
        """(font, height, weight, flags): the fields of g6_draw_text_style."""
        weight = int(self.weight) if self.weight else (700 if self.bold else 400)
        flags = (E.TEXT_ITALIC if self.italic else 0) | (E.TEXT_SHADOW if self.shadow else 0) | _ALIGN[self.align]
        return self.font, float(self.size), weight, flags


def _style(style: TextStyle | None, kw: dict) -> TextStyle:
    if style is None:
        style = TextStyle()
    return dataclasses.replace(style, **kw) if kw else style


class Size(NamedTuple):
    w: float = 0.0
    h: float = 0.0


@dataclass(frozen=True)
class Screen:
    width: float = CANVAS_W          # the canvas (always 1920 x 1080)
    height: float = CANVAS_H
    pixel_width: int = 1920          # the game's real resolution
    pixel_height: int = 1080
    items_left: int = 0              # draw-list entries left this frame
    frame: int = 0                   # draw frame counter (one per script tick)


# ------------------------------------------------------------------ the user-facing helper (C++ g6::draw::Draw)
class Image:
    """An image you made with ``draw.image``. Lives until ``destroy()`` (or the end of a ``with`` block, or the
    plugin's unload); it is not freed by the garbage collector."""

    def __init__(self, api=None, image_id: int = 0, width: int = 0, height: int = 0) -> None:
        self._api, self._id, self._w, self._h = api, int(image_id), int(width), int(height)

    def __bool__(self) -> bool:
        return self._id != 0

    @property
    def id(self) -> int:
        return self._id

    @property
    def width(self) -> int:    # pixels
        return self._w

    @property
    def height(self) -> int:
        return self._h

    def draw(self, x: float, y: float, w: float, h: float, tint=white) -> bool:
        """Draw it with its top-left corner at (x, y), stretched to w x h canvas units, multiplied by ``tint``."""
        return bool(self._api and self._id) and self._api.image(self._id, x, y, w, h, to_rgba(tint)) == OK

    def draw_ex(self, x: float, y: float, w: float, h: float, rotation: float = 0.0, tint=white,
                u0: float = 0.0, v0: float = 0.0, u1: float = 1.0, v1: float = 1.0) -> bool:
        """Rotated (degrees, clockwise about the centre) and/or a part of the image (u0, v0, u1, v1 in 0..1)."""
        if not (self._api and self._id):
            return False
        return self._api.image_ex(self._id, x, y, w, h, u0, v0, u1, v1, rotation, to_rgba(tint)) == OK

    def destroy(self) -> None:
        if self._api and self._id:
            self._api.image_destroy(self._id)
        self._id = 0

    def __enter__(self) -> "Image":
        return self

    def __exit__(self, *exc) -> None:
        self.destroy()

    def __repr__(self) -> str:
        return f"Image(id={self._id:#x}, {self._w}x{self._h})"


class Draw:
    """Drawing over one backend draw layer (``backend.draw``). ``api`` None (no draw layer): every call does
    nothing and returns False. Most mods use the module functions (``draw.rect`` ...), which use the current
    runtime's layer."""

    def __init__(self, api=None) -> None:
        self.api = api
        self._last = OK

    def _ok(self, st: int) -> bool:
        self._last = st
        return st == OK

    def available(self) -> bool:
        """True when the game will draw what you ask (the runtime's draw layer is running)."""
        return self.api is not None and self.api.caps() != 0

    def status(self) -> int:
        """Why the last call returned False (g6_status: 1 invalid argument, 5 not on the script thread,
        8 no draw layer, 100 budget used up or refused)."""
        return self._last

    def status_text(self) -> str:
        return STATUS_TEXT.get(self._last, f"status {self._last}")

    def rect(self, x: float, y: float, w: float, h: float, color) -> bool:
        c = to_rgba(color)
        return self._ok(self.api.rect(x, y, w, h, c) if self.api else NOT_IMPLEMENTED)

    def outline(self, x: float, y: float, w: float, h: float, thickness: float, color) -> bool:
        """A rectangle outline ``thickness`` units wide (four rects)."""
        if not (w > 0 and h > 0 and thickness > 0):
            return self._ok(INVALID_ARG)
        if thickness * 2 >= w or thickness * 2 >= h:   # half the box or more: it is filled
            return self.rect(x, y, w, h, color)
        t = thickness
        sides = [self.rect(x, y, w, t, color), self.rect(x, y + h - t, w, t, color),
                 self.rect(x, y + t, t, h - 2 * t, color), self.rect(x + w - t, y + t, t, h - 2 * t, color)]
        return all(sides)

    def text(self, s: str, x: float, y: float, color=white, style: TextStyle | None = None, **style_kw) -> bool:
        """UTF-8 text; '\\n' starts a new line. ``x`` is set by the alignment, ``y`` is the top."""
        st = _style(style, style_kw)
        c = to_rgba(color)
        if not self.api:
            return self._ok(NOT_IMPLEMENTED)
        s = str(s)
        if "\0" in s:
            return self._ok(INVALID_ARG)
        return self._ok(self.api.text(s, x, y, c, st.to_c()))

    def text_size(self, s: str, style: TextStyle | None = None, **style_kw) -> Size:
        """The size ``text()`` would cover, in canvas units (Size(0, 0) when it cannot be measured)."""
        st = _style(style, style_kw)
        if not self.api:
            self._ok(NOT_IMPLEMENTED)
            return Size()
        s = str(s)
        if "\0" in s:
            self._ok(INVALID_ARG)
            return Size()
        status_, w, h = self.api.text_size(s, st.to_c())
        self._ok(status_)
        return Size(w, h) if status_ == OK else Size()

    def image(self, width: int, height: int, pixels, stride: int = 0) -> Image:
        """An image from 8-bit RGBA pixels (bytes, R G B A per pixel, rows top to bottom; ``stride`` = bytes per
        row, 0 = width * 4). The pixels are copied. An empty Image (``bool(img)`` False) on failure."""
        if not self.api:
            self._ok(NOT_IMPLEMENTED)
            return Image()
        w, h, stride = int(width), int(height), int(stride)
        data = memoryview(pixels).tobytes()   # bytes, bytearray, memoryview, array: a TypeError for anything else
        row = stride if stride else w * 4
        if w <= 0 or h <= 0 or stride < 0 or (stride and stride < w * 4) or len(data) < row * (h - 1) + w * 4:
            self._ok(INVALID_ARG)
            return Image()
        st, image_id = self.api.image_create(w, h, data, stride)
        if not self._ok(st):
            return Image()
        return Image(self.api, image_id, w, h)

    def layer(self, n: int) -> bool:
        """Draw order for what you draw next in this tick: 0..11 (the game's SET_SCRIPT_GFX_DRAW_ORDER values);
        -1 = the game's order. Which values put it above the HUD is not measured yet."""
        return self._ok(self.api.set_layer(int(n)) if self.api else NOT_IMPLEMENTED)

    def screen(self) -> Screen:
        return self.api.screen() if self.api else Screen()


# ------------------------------------------------------------------ module functions (the current runtime)
_cache: list = [None, None]   # [backend draw layer, Draw]


def _current() -> Draw:
    from . import runtime as _rt
    api = getattr(_rt.current().backend, "draw", None)
    if _cache[0] is not api or _cache[1] is None:
        _cache[0], _cache[1] = api, Draw(api)
    return _cache[1]


def available() -> bool:
    return _current().available()


def status() -> int:
    """Why the last module-level drawing call returned False (a g6_status number)."""
    return _current().status()


def status_text() -> str:
    return _current().status_text()


def rect(x: float, y: float, w: float, h: float, color) -> bool:
    return _current().rect(x, y, w, h, color)


def outline(x: float, y: float, w: float, h: float, thickness: float, color) -> bool:
    return _current().outline(x, y, w, h, thickness, color)


def text(s: str, x: float, y: float, color=white, style: TextStyle | None = None, **style_kw) -> bool:
    return _current().text(s, x, y, color, style, **style_kw)


def text_size(s: str, style: TextStyle | None = None, **style_kw) -> Size:
    return _current().text_size(s, style, **style_kw)


def image(width: int, height: int, pixels, stride: int = 0) -> Image:
    return _current().image(width, height, pixels, stride)


def layer(n: int) -> bool:
    return _current().layer(n)


def screen() -> Screen:
    return _current().screen()


# ------------------------------------------------------------------ backend layers
class PyDraw:
    """The draw layer of ``MockBackend``: ``draw_engine.Engine``, same rules and transcript format as the C mock
    (text sizes estimated). ``frame_begin`` runs at the start of every ``MockBackend.step``, as in
    g6_mock_step; ``transcript`` is what was drawn since, ``last_frame`` what was drawn before the latest step."""

    def __init__(self, in_frame=lambda: False) -> None:
        self.engine = E.Engine()
        self.in_frame = in_frame          # MockBackend wires its UI's in_frame: drawing is refused there
        self.last_frame = ""
        self._frame = 0                   # draw frame counter, as the C mock's: one per step, from 1
        self.engine.frame_begin(self._next_frame())

    def _next_frame(self) -> int:
        self._frame += 1
        return self._frame

    def _gate(self) -> int:
        return NOT_ON_SCRIPT_THREAD if self.in_frame() else OK

    # -- mock controls (the g6_mock_draw_* exports)
    def frame_begin(self) -> None:
        self.last_frame = self.transcript
        self.engine.lines.clear()
        self.engine.frame_begin(self._next_frame())

    @property
    def transcript(self) -> str:
        return "".join(line + "\n" for line in self.engine.lines)

    @property
    def live_images(self) -> int:
        return self.engine.live

    def set_screen(self, pixel_w: int, pixel_h: int) -> None:
        self.engine.set_screen(int(pixel_w), int(pixel_h))

    def reset(self) -> None:
        self.engine.shutdown()
        self.engine = E.Engine()
        self.engine.frame_begin(self._next_frame())

    # -- g6_draw_api
    def caps(self) -> int:
        return CAP_RECT | CAP_IMAGE | CAP_TEXT

    def screen(self) -> Screen:
        e = self.engine
        return Screen(CANVAS_W, CANVAS_H, e.pixel_w, e.pixel_h, e.items_left(), self._frame)

    def rect(self, x, y, w, h, rgba: int) -> int:
        st = self._gate()
        return st if st != OK else self.engine.rect(E.f32(x), E.f32(y), E.f32(w), E.f32(h), rgba)

    def text(self, s: str, x, y, rgba: int, style) -> int:
        st = self._gate()
        return st if st != OK else self.engine.text_draw(s, E.f32(x), E.f32(y), rgba, style)

    def text_size(self, s: str, style) -> tuple[int, float, float]:
        return self.engine.text_size(s, style)

    def image_create(self, w: int, h: int, data: bytes, stride: int) -> tuple[int, int]:
        st = self._gate()
        return (st, 0) if st != OK else self.engine.image_create(w, h, data is not None, stride)

    def image_destroy(self, image_id: int) -> int:
        return self.engine.image_destroy(image_id)

    def image(self, image_id: int, x, y, w, h, tint: int) -> int:
        st = self._gate()
        return st if st != OK else self.engine.image(image_id, E.f32(x), E.f32(y), E.f32(w), E.f32(h), tint)

    def image_ex(self, image_id: int, x, y, w, h, u0, v0, u1, v1, rotation, tint: int) -> int:
        st = self._gate()
        if st != OK:
            return st
        f = E.f32
        return self.engine.sprite(image_id, f(x), f(y), f(w), f(h), f(u0), f(v0), f(u1), f(v1), f(rotation), tint)

    def set_layer(self, n: int) -> int:
        st = self._gate()
        if st != OK:
            return st
        if n < -1 or n > 11:
            return INVALID_ARG
        if n >= 0:
            self.engine.lines.append(f"layer {n}")
        return OK


# ------------------------------------------------------------------ ctypes over g6_draw_api
class G6DrawTextStyle(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("font", ctypes.c_char_p), ("height", ctypes.c_float),
                ("weight", ctypes.c_uint32), ("flags", ctypes.c_uint32)]


class G6DrawScreen(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("canvas_w", ctypes.c_float), ("canvas_h", ctypes.c_float),
                ("pixel_w", ctypes.c_uint32), ("pixel_h", ctypes.c_uint32), ("items_left", ctypes.c_uint32),
                ("_pad", ctypes.c_uint32), ("frame", ctypes.c_uint64)]


class G6DrawSprite(ctypes.Structure):
    _fields_ = [("size", ctypes.c_uint32), ("x", ctypes.c_float), ("y", ctypes.c_float), ("w", ctypes.c_float),
                ("h", ctypes.c_float), ("u0", ctypes.c_float), ("v0", ctypes.c_float), ("u1", ctypes.c_float),
                ("v1", ctypes.c_float), ("rotation_deg", ctypes.c_float), ("tint", ctypes.c_uint32)]


_st, _u32, _f = ctypes.c_int, ctypes.c_uint32, ctypes.c_float
_FN = ctypes.CFUNCTYPE


class G6DrawApi(ctypes.Structure):
    _fields_ = [
        ("size", _u32), ("abi_major", ctypes.c_uint16), ("abi_minor", ctypes.c_uint16),
        ("caps", _FN(_u32)),
        ("screen", _FN(_st, ctypes.POINTER(G6DrawScreen))),
        ("rect", _FN(_st, _f, _f, _f, _f, _u32)),
        ("text", _FN(_st, ctypes.c_char_p, _f, _f, _u32, ctypes.POINTER(G6DrawTextStyle))),
        ("text_size", _FN(_st, ctypes.c_char_p, ctypes.POINTER(G6DrawTextStyle), ctypes.POINTER(_f),
                          ctypes.POINTER(_f))),
        ("image_create", _FN(_st, _u32, _u32, ctypes.c_void_p, _u32, ctypes.POINTER(_u32))),
        ("image_destroy", _FN(_st, _u32)),
        ("image", _FN(_st, _u32, _f, _f, _f, _f, _u32)),
        ("image_ex", _FN(_st, _u32, ctypes.POINTER(G6DrawSprite))),
        ("set_layer", _FN(_st, ctypes.c_int32)),
    ]


DRAW_ABI_MAJOR = 1


def _c_style(style) -> G6DrawTextStyle:
    font, height, weight, flags = style
    return G6DrawTextStyle(ctypes.sizeof(G6DrawTextStyle), font.encode("utf-8") if font else None, height,
                           weight, flags)


class CDraw:
    """The C table. ``table`` is a G6DrawApi (from the host table, or ``from_address`` of ``_g6.draw_api()``).
    ``mock_dll``: gta6mod_mock.dll, whose g6_mock_draw_* exports back ``transcript`` and the other mock controls."""

    def __init__(self, table: G6DrawApi, mock_dll=None) -> None:
        self.t = table
        self._dll = mock_dll
        self.last_frame = ""
        if mock_dll is not None:
            mock_dll.g6_mock_draw_transcript.restype = ctypes.c_char_p
            mock_dll.g6_mock_draw_screen.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
            mock_dll.g6_mock_draw_live_images.restype = ctypes.c_uint32

    @classmethod
    def from_address(cls, addr: int) -> "CDraw | None":
        if not addr:
            return None
        t = G6DrawApi.from_address(addr)
        if t.abi_major != DRAW_ABI_MAJOR or t.size < ctypes.sizeof(G6DrawApi):
            return None
        return cls(t)

    # -- g6_draw_api
    def caps(self) -> int:
        return int(self.t.caps())

    def screen(self) -> Screen:
        s = G6DrawScreen()
        s.size = ctypes.sizeof(s)
        if self.t.screen(ctypes.byref(s)) != OK:
            return Screen()
        return Screen(s.canvas_w, s.canvas_h, s.pixel_w, s.pixel_h, s.items_left, int(s.frame))

    def rect(self, x, y, w, h, rgba: int) -> int:
        return int(self.t.rect(x, y, w, h, rgba))

    def text(self, s: str, x, y, rgba: int, style) -> int:
        cs = _c_style(style)
        return int(self.t.text(s.encode("utf-8"), x, y, rgba, ctypes.byref(cs)))

    def text_size(self, s: str, style) -> tuple[int, float, float]:
        cs = _c_style(style)
        w, h = _f(), _f()
        st = self.t.text_size(s.encode("utf-8"), ctypes.byref(cs), ctypes.byref(w), ctypes.byref(h))
        return int(st), float(w.value), float(h.value)

    def image_create(self, w: int, h: int, data: bytes, stride: int) -> tuple[int, int]:
        buf = ctypes.create_string_buffer(data, len(data))
        out = _u32()
        st = self.t.image_create(w, h, ctypes.cast(buf, ctypes.c_void_p), stride, ctypes.byref(out))
        return int(st), int(out.value)

    def image_destroy(self, image_id: int) -> int:
        return int(self.t.image_destroy(image_id))

    def image(self, image_id: int, x, y, w, h, tint: int) -> int:
        return int(self.t.image(image_id, x, y, w, h, tint))

    def image_ex(self, image_id: int, x, y, w, h, u0, v0, u1, v1, rotation, tint: int) -> int:
        s = G6DrawSprite(ctypes.sizeof(G6DrawSprite), x, y, w, h, u0, v0, u1, v1, rotation, tint)
        return int(self.t.image_ex(image_id, ctypes.byref(s)))

    def set_layer(self, n: int) -> int:
        return int(self.t.set_layer(n))

    # -- mock controls (gta6mod_mock.dll only)
    def _mock(self):
        if self._dll is None:
            raise RuntimeError("only the mock runtime (gta6mod_mock.dll) records a draw transcript")
        return self._dll

    @property
    def is_mock(self) -> bool:
        return self._dll is not None

    @property
    def transcript(self) -> str:
        return (self._mock().g6_mock_draw_transcript() or b"").decode("utf-8", "replace")

    @property
    def live_images(self) -> int:
        return int(self._mock().g6_mock_draw_live_images())

    def set_screen(self, pixel_w: int, pixel_h: int) -> None:
        self._mock().g6_mock_draw_screen(pixel_w, pixel_h)

    def reset(self) -> None:
        self._mock().g6_mock_draw_reset()
