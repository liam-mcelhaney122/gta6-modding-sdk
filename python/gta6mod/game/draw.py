"""2D drawing through the raw draw natives (findings/phase5/34_natives_round2.md and 41_native_draw.md).

For boxes, text, images and menus, use ``gta6mod.draw`` and ``gta6mod.menu`` instead (sdk/docs/draw.md): they draw
through the same game list, on a 1920 x 1080 canvas with top-left corners, and handle text. This module is the
thin native layer: units are 0..1 of the screen and (x, y) is the CENTRE.

    from gta6mod.game import draw

    @m.loop
    def overlay():
        draw.rect(0.5, 0.08, 0.32, 0.05, (0, 0, 0, 160))   # every tick: one draw item per call

Both natives are named at **medium** confidence and are unverified live. What is observed: their handlers
reach the builder ``0x143c34710``, which takes a centre x/y, a width and a height (it stores x ± w/2 and
y ± h/2), a float at item +0x1c, four ints clamped to 0..255 and packed into one colour word, and two UV pairs;
items come from a per-frame buffer, so a rectangle has to be drawn again on every tick. Finding 41 adds: units
are 0..1 of the screen (the renderer maps the stored rect to the screen), the +0x1c float is a rotation in
RADIANS (the renderer feeds it to cosf/sinf), the colour order is red, green, blue, alpha. Not yet seen live. Natives: call from a script tick, never from a ``gta6mod.ui`` frame function.
"""
from __future__ import annotations

from . import names as n


def _rgba(color) -> tuple[int, int, int, int]:
    c = tuple(int(v) for v in color)
    if len(c) == 3:
        return c[0], c[1], c[2], 255
    if len(c) == 4:
        return c[0], c[1], c[2], c[3]
    raise ValueError(f"color must be (r, g, b) or (r, g, b, a), got {len(c)} values")


class _Draw:
    def rect(self, x: float, y: float, width: float, height: float, color, heading: float = 0.0,
             p0: int = -1) -> None:
        """_DRAW_RECT (medium): a filled rectangle centred on (``x``, ``y``). ``color`` is (r, g, b) or
        (r, g, b, a), each 0..255 (the builder clamps; alpha defaults to 255).

        ``heading`` is a rotation in radians about the centre.
        ``p0`` is the native's first int: 0..7 picks an entry of the 8-entry table ``0x14ab42e40`` (``0x140dc57f0``);
        a non-zero entry makes the item draw a game texture looked up by that id instead of a flat colour. -1 (the
        default) always gives a plain rectangle; 0 does only while that table's first entry is empty.
        """
        r, g, b, a = _rgba(color)
        n.unknown.draw_rect(int(p0), float(x), float(y), float(width), float(height), float(heading), r, g, b, a)

    def sprite_with_uv(self, texture_dict_raw: int, texture_name_raw: int, x: float, y: float, width: float,
                       height: float, color, uv, heading: float = 0.0) -> None:
        """_DRAW_SPRITE_WITH_UV (medium): a textured rectangle centred on (``x``, ``y``) with the texture
        coordinates ``uv`` = (u1, v1, u2, v2), passed in that order.

        ``texture_dict_raw`` and ``texture_name_raw`` are the native's two 64-bit arguments, passed unchanged:
        they go to the texture lookup ``0x1444fb010``, and whether they are script string objects or 64-bit
        keys is not established, so the SDK cannot build them from a name yet. ``color`` and ``heading`` are
        as for ``rect``.
        """
        r, g, b, a = _rgba(color)
        u1, v1, u2, v2 = (float(v) for v in uv)
        n.graphics.draw_sprite_with_uv(int(texture_dict_raw) & 0xFFFFFFFFFFFFFFFF,
                                       int(texture_name_raw) & 0xFFFFFFFFFFFFFFFF, float(x), float(y),
                                       float(width), float(height), float(heading), r, g, b, a, u1, v1, u2, v2)


draw = _Draw()
