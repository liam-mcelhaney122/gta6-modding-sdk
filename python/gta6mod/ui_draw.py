"""gta6mod.ui.draw: HUD drawing (gauges, meters, markers, HUD text) on the overlay, over g6_ui_draw_api.

    from gta6mod import ui
    from gta6mod.ui import draw

    @ui.hud("rpm")                       # = ui.on_frame("rpm", always=True): drawn while the menu is hidden too
    def rpm_gauge(frame):
        cx, cy = frame.width - 160, frame.height - 160
        draw.circle_filled(cx, cy, 120, (0.04, 0.05, 0.08, 0.78))
        draw.ring_filled(cx, cy, 108, 116, math.radians(60), math.radians(135 - 90), draw.rgba(255, 59, 48))
        draw.text(cx, cy + 40, "3", size=40, align="center", valign="middle")

Contract (the same in C, Python and Luau; sdk/docs/ui_draw.md):

* Pixels of the back buffer (``frame.width`` x ``frame.height``), origin top-left, x right, y down.
* Angles in radians: 0 points right (3 o'clock) and a growing angle turns CLOCKWISE on screen (y is down), so
  ``pi/2`` points down and ``-pi/2`` up. An arc from ``a0`` to ``a1`` runs clockwise when ``a1 > a0``.
* Colors: ``(r, g, b)`` or ``(r, g, b, a)`` floats 0..1 (as ``ui.text_colored``), or a packed int from
  ``draw.rgba(r, g, b, a=255)`` (bytes; r in the low byte, as G6_UI_RGBA).
* Layers: each frame function starts on ``"background"`` (under every menu window); ``set_layer("foreground")``
  draws over the windows.
* Draw calls work only inside a ``ui.on_frame`` / ``ui.hud`` function. Elsewhere they do nothing and return
  False, and the first such call is logged (unlike widgets, which raise). Bad input (NaN or infinite numbers, a
  coordinate beyond 1e6, a radius, thickness, segment count, text size or text out of range) raises
  ``ValueError``: the rules of runtime/src/ui_draw_check.h, checked here before the call.
* ``text_size`` and ``viewport`` work anywhere. In game the overlay limits each plugin to 65536 vertices and 16384
  draw calls per frame (all Python mods share the g6_python plugin's budget); calls past it are not drawn.
* In game (g6_python.dll) the calls are recorded with the frame function once per script tick and replayed by
  the runtime every frame (sdk/docs/python_host.md, "Python UI"): a HUD shows the values of the last tick.
"""
from __future__ import annotations

import math
import struct
from contextlib import contextmanager
from dataclasses import dataclass
from typing import Iterable, Sequence

__all__ = ["available", "rgba", "viewport", "text_size", "set_layer", "push_clip_rect", "pop_clip_rect", "clip",
           "line", "polyline", "convex_poly_filled", "circle", "circle_filled", "arc", "ring_filled", "rect",
           "rect_filled", "text", "to_rgba", "Viewport", "WHITE", "BLACK"]

# gta6mod.h, "HUD drawing"
LAYER_BACKGROUND, LAYER_FOREGROUND = 0, 1
ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT = 0x0, 0x1, 0x2
ALIGN_TOP, ALIGN_MIDDLE, ALIGN_BOTTOM = 0x0, 0x4, 0x8
POLYLINE_CLOSED = 0x1
MAX_COORD = 1.0e6
MAX_THICKNESS = 256.0
MAX_TEXT_SIZE = 512.0
MAX_ANGLE = 1.0e4
MAX_POINTS = 4096
MAX_SEGMENTS = 512
MAX_TEXT_BYTES = 4096
MAX_CLIP_DEPTH = 32

_LAYERS = {"background": LAYER_BACKGROUND, "foreground": LAYER_FOREGROUND}
_HALIGN = {"left": ALIGN_LEFT, "center": ALIGN_CENTER, "right": ALIGN_RIGHT}
_VALIGN = {"top": ALIGN_TOP, "middle": ALIGN_MIDDLE, "bottom": ALIGN_BOTTOM}


@dataclass(frozen=True)
class Viewport:
    width: float        # back buffer size in pixels (the drawing space)
    height: float
    dpi_scale: float    # the game window's DPI / 96
    font_size: float    # the overlay font's size in pixels (text size 0 draws at this size)
    frame: int          # the overlay frame these values belong to


def rgba(r: int, g: int, b: int, a: int = 255) -> int:
    """Packed color from bytes 0..255 (G6_UI_RGBA)."""
    for v in (r, g, b, a):
        if not 0 <= int(v) <= 255:
            raise ValueError(f"color byte {v} is not 0..255")
    return int(r) | int(g) << 8 | int(b) << 16 | int(a) << 24


WHITE = rgba(255, 255, 255)
BLACK = rgba(0, 0, 0)


# ------------------------------------------------------------------ value checks (runtime/src/ui_draw_check.h)
def f32(v) -> float:
    """``v`` as the C ABI's float: rounded to single precision; beyond its range it is infinite (as a C cast)."""
    v = float(v)
    if math.isfinite(v) and abs(v) > 3.4028234663852886e38:
        return math.copysign(math.inf, v)
    try:
        return struct.unpack("<f", struct.pack("<f", v))[0]
    except OverflowError:
        return math.copysign(math.inf, v)


def _num(name: str, v, lo: float, hi: float, lo_open: bool = False) -> float:
    x = f32(v)
    if not math.isfinite(x) or x > hi or x < lo or (lo_open and x == lo):
        raise ValueError(f"ui.draw: {name} {v!r} is not finite or out of range")
    return x


def _coord(name: str, v) -> float:
    return _num(name, v, -MAX_COORD, MAX_COORD)


def _radius(name: str, v) -> float:
    return _num(name, v, 0.0, MAX_COORD)


def _thickness(v) -> float:
    return _num("thickness", v, 0.0, MAX_THICKNESS, lo_open=True)


def _angle(name: str, v) -> float:
    return _num(name, v, -MAX_ANGLE, MAX_ANGLE)


def _segments(v) -> int:
    s = int(v)
    if s != v or not (s == 0 or 3 <= s <= MAX_SEGMENTS):
        raise ValueError(f"ui.draw: segments {v!r} is not 0 (automatic) or 3..{MAX_SEGMENTS}")
    return s


def _text_size_px(v) -> float:
    x = f32(v)
    if not math.isfinite(x) or not (x == 0.0 or 1.0 <= x <= MAX_TEXT_SIZE):
        raise ValueError(f"ui.draw: text size {v!r} is not 0 (font size) or 1..{MAX_TEXT_SIZE:g}")
    return x


def _text(v) -> str:
    """``str(v)`` up to its first NUL (a C string ends there), at most 4096 UTF-8 bytes."""
    b = str(v).encode("utf-8")
    nul = b.find(b"\0")
    if nul >= 0:
        b = b[:nul]
    if len(b) > MAX_TEXT_BYTES:
        raise ValueError(f"ui.draw: text of {len(b)} bytes (at most {MAX_TEXT_BYTES})")
    return b.decode("utf-8")


def to_rgba(c) -> int:
    """A color argument as the packed RGBA int of the C ABI."""
    if isinstance(c, bool):
        raise TypeError("ui.draw: a color is (r, g, b[, a]) floats 0..1 or an int from draw.rgba")
    if isinstance(c, int):
        if not 0 <= c <= 0xFFFFFFFF:
            raise ValueError(f"ui.draw: packed color {c} is not a 32-bit RGBA value")
        return c
    t = tuple(float(v) for v in c)
    if len(t) == 3:
        t = t + (1.0,)
    if len(t) != 4 or not all(math.isfinite(v) for v in t):
        raise ValueError("ui.draw: a color is (r, g, b) or (r, g, b, a), each a finite 0..1")
    b = [int(min(max(v, 0.0), 1.0) * 255.0 + 0.5) for v in t]
    return b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24


def _points(pts: Iterable[Sequence[float]], minimum: int) -> list[tuple[float, float]]:
    out = []
    for p in pts:
        if len(out) >= MAX_POINTS:
            raise ValueError(f"ui.draw: more than {MAX_POINTS} points")
        x, y = p
        out.append((_coord("x", x), _coord("y", y)))
    if len(out) < minimum:
        raise ValueError(f"ui.draw: at least {minimum} points")
    return out


def align_bits(align: str = "left", valign: str = "top") -> int:
    try:
        return _HALIGN[align] | _VALIGN[valign]
    except KeyError:
        raise ValueError(f"ui.draw: align is left/center/right and valign top/middle/bottom, not {align!r}/{valign!r}") from None


# ------------------------------------------------------------------ dispatch
_outside_logged = [False]


def _backend_ui():
    """The UI backend of the running frame function, or None (outside one: logged once)."""
    from . import ui as _ui
    if not _ui._in_frame:
        if not _outside_logged[0]:
            _outside_logged[0] = True
            _ui._log("WARN", "ui.draw", "draw call outside a ui.on_frame / ui.hud function: ignored "
                                        "(draw calls work only inside one; logged once)")
        return None
    return _ui._current.backend.ui if _ui._current is not None else _ui._ui()


def _call(op: str, *args) -> bool:
    u = _backend_ui()
    if u is None:
        return False
    if not getattr(u, "draw_available", False):
        return False
    return bool(u.draw(op, args))


def _any_ui():
    from . import runtime as _rt
    try:
        return _rt.current().backend.ui
    except RuntimeError:
        return None


def available() -> bool:
    """True when the current backend's UI layer can draw (a runtime of UI ABI 1.0, or none, cannot)."""
    u = _any_ui()
    return bool(u is not None and getattr(u, "draw_available", False))


def viewport() -> Viewport | None:
    """The overlay's drawing space as of the last frame, or None when the backend cannot say (no frame yet, no
    drawing). Any time, any script."""
    u = _any_ui()
    if u is None or not getattr(u, "draw_available", False):
        return None
    return u.viewport()


def text_size(text: str, size: float = 0.0) -> tuple[float, float]:
    """(width, height) in pixels of ``text`` at ``size`` (0 = the overlay font's size). Lines split at "\\n".
    (0, 0) while the overlay has not drawn a frame yet (it measures with its font)."""
    t = _text(text)
    sz = _text_size_px(size)
    u = _any_ui()
    if u is None or not getattr(u, "draw_available", False):
        return 0.0, 0.0
    return u.text_size(sz, t)


# ------------------------------------------------------------------ primitives
def set_layer(layer: str) -> bool:
    """"background" (under the menu windows; each frame function starts there) or "foreground"."""
    if layer not in _LAYERS:
        raise ValueError(f"ui.draw: layer is 'background' or 'foreground', not {layer!r}")
    return _call("set_layer", _LAYERS[layer])


def push_clip_rect(x0: float, y0: float, x1: float, y1: float) -> bool:
    """Clip what follows (on the current layer) to the rectangle, intersected with the current clip. Pop it with
    ``pop_clip_rect`` in the same frame function; ``with draw.clip(...)`` does both."""
    return _call("push_clip_rect", _coord("x0", x0), _coord("y0", y0), _coord("x1", x1), _coord("y1", y1))


def pop_clip_rect() -> bool:
    return _call("pop_clip_rect")


@contextmanager
def clip(x0: float, y0: float, x1: float, y1: float):
    pushed = push_clip_rect(x0, y0, x1, y1)
    try:
        yield pushed
    finally:
        if pushed:
            pop_clip_rect()


def line(x0: float, y0: float, x1: float, y1: float, color, thickness: float = 1.0) -> bool:
    return _call("line", _coord("x0", x0), _coord("y0", y0), _coord("x1", x1), _coord("y1", y1), to_rgba(color),
                 _thickness(thickness))


def polyline(points: Iterable[Sequence[float]], color, thickness: float = 1.0, closed: bool = False) -> bool:
    """Lines through ``points`` ((x, y) pairs, 2..4096); ``closed`` joins the last to the first."""
    return _call("polyline", _points(points, 2), to_rgba(color), _thickness(thickness),
                 POLYLINE_CLOSED if closed else 0)


def convex_poly_filled(points: Iterable[Sequence[float]], color) -> bool:
    """A filled CONVEX polygon (3..4096 points); a concave outline fills wrongly (split it into convex parts)."""
    return _call("convex_poly_filled", _points(points, 3), to_rgba(color))


def circle(cx: float, cy: float, radius: float, color, thickness: float = 1.0, segments: int = 0) -> bool:
    return _call("circle", _coord("cx", cx), _coord("cy", cy), _radius("radius", radius), to_rgba(color),
                 _segments(segments), _thickness(thickness))


def circle_filled(cx: float, cy: float, radius: float, color, segments: int = 0) -> bool:
    return _call("circle_filled", _coord("cx", cx), _coord("cy", cy), _radius("radius", radius), to_rgba(color),
                 _segments(segments))


def arc(cx: float, cy: float, radius: float, a0: float, a1: float, color, thickness: float = 1.0,
        segments: int = 0) -> bool:
    """The circle line from angle ``a0`` to ``a1`` (radians, clockwise when a1 > a0; at most a full turn).
    ``segments`` counts for a full circle (0 = automatic)."""
    return _call("arc", _coord("cx", cx), _coord("cy", cy), _radius("radius", radius), _angle("a0", a0),
                 _angle("a1", a1), to_rgba(color), _segments(segments), _thickness(thickness))


def ring_filled(cx: float, cy: float, r_inner: float, r_outer: float, a0: float, a1: float, color,
                segments: int = 0) -> bool:
    """The filled ring sector between ``r_inner`` (0 = a pie slice) and ``r_outer`` from ``a0`` to ``a1``: a red
    zone, a bar gauge."""
    ri, ro = _radius("r_inner", r_inner), _radius("r_outer", r_outer)
    if not ri < ro:
        raise ValueError("ui.draw: r_inner must be below r_outer")
    return _call("ring_filled", _coord("cx", cx), _coord("cy", cy), ri, ro, _angle("a0", a0), _angle("a1", a1),
                 to_rgba(color), _segments(segments))


def rect(x0: float, y0: float, x1: float, y1: float, color, rounding: float = 0.0, thickness: float = 1.0) -> bool:
    return _call("rect", _coord("x0", x0), _coord("y0", y0), _coord("x1", x1), _coord("y1", y1), to_rgba(color),
                 _radius("rounding", rounding), _thickness(thickness))


def rect_filled(x0: float, y0: float, x1: float, y1: float, color, rounding: float = 0.0) -> bool:
    return _call("rect_filled", _coord("x0", x0), _coord("y0", y0), _coord("x1", x1), _coord("y1", y1), to_rgba(color),
                 _radius("rounding", rounding))


def text(x: float, y: float, text_: str, color=WHITE, size: float = 0.0, align: str = "left",
         valign: str = "top") -> bool:
    """``text_`` with its anchor at (x, y): ``align`` left/center/right and ``valign`` top/middle/bottom say which
    point of the text block that is (each line is aligned on its own). ``size`` in pixels, 0 = the font size."""
    return _call("text", _coord("x", x), _coord("y", y), _text_size_px(size), to_rgba(color), align_bits(align, valign),
                 _text(text_))


# ------------------------------------------------------------------ the mock font (both mocks; ui_draw_check.h)
MOCK_FONT_SIZE = 13.0


def mock_text_size(size: float, text_: str) -> tuple[float, float]:
    """g6dc_mock_text_size: a monospaced 13 px font with a 7 px advance, measured as ImFont::CalcTextSizeA does."""
    sz = MOCK_FONT_SIZE if size == 0.0 else float(size)
    width = line_w = height = 0.0
    for ch in text_:
        if ch == "\n":
            width = max(width, line_w)
            height += sz
            line_w = 0.0
            continue
        if ch == "\r":
            continue
        line_w += 7.0 * sz / 13.0
    width = max(width, line_w)
    if line_w > 0 or height == 0:
        height += sz
    return f32(width), f32(height)
