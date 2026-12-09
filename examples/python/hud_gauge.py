"""HUD gauge: a tachometer drawn with gta6mod.ui.draw (sdk/docs/ui_draw.md) in the lower right corner, also while
the menu is hidden. Twin of sdk/luau/examples/hud_gauge (same calls, same mock transcript:
sdk/tests/ui/hud_gauge.ui.txt).

The needle follows a MOCK value: a script steps ``rpm`` through a fixed list every 250 ms of game time. A real
mod reads the engine speed in a script tick (natives) and stores it for the frame function, which must not call
natives. The geometry is that of sdk/examples/manual_transmission/gauges (a 200-unit dial, 0 degrees up,
clockwise, sweep -135..+135), scaled to the screen height.

Angles: ui.draw takes radians with 0 pointing right and clockwise growth (y is down), so a gauge angle of ``deg``
(0 = up) is ``radians(deg) - pi/2``.

    python -m gta6mod run sdk/examples/python/hud_gauge.py --ms 1000 --print-ui
"""
import math

from gta6mod import ui
from gta6mod.game import Mod
from gta6mod.ui import draw

m = Mod("hud_gauge")

MAX_RPM, REDLINE = 9000, 7500
SWEEP0, SWEEP1 = -135.0, 135.0
ACCENT = draw.rgba(255, 59, 48)
FACE = (0.043, 0.055, 0.078, 0.78)
NEEDLE = [(100, 18), (102.6, 100), (102.6, 114), (97.4, 114), (97.4, 100)]   # gauges.js needleSvg, pointing up
MOCK_RPM = [800, 2600, 5200, 7800, 6100, 3000]                              # the mock value, one step per 250 ms
MOCK_GEAR = ["N", "1", "2", "3", "3", "2"]

view = {"rpm": 0.0, "gear": "N", "step": 0}


@m.every(250)
def follow_mock_engine():
    i = view["step"] % len(MOCK_RPM)
    view["rpm"] = float(MOCK_RPM[i])
    view["gear"] = MOCK_GEAR[i]
    view["step"] += 1


def gauge_angle(rpm: float) -> float:
    """rpm -> screen angle in radians (ui.draw's convention)."""
    t = min(max(rpm / MAX_RPM, 0.0), 1.0)
    return math.radians(SWEEP0 + t * (SWEEP1 - SWEEP0)) - math.pi / 2


@ui.hud("hud_gauge")
def tachometer(frame):
    u = 1.5 * frame.height / 1080.0               # pixels per gauge unit (the dial is 200 units wide)
    cx, cy = frame.width - 110 * u, frame.height - 110 * u

    def at(x: float, y: float) -> tuple[float, float]:
        return cx + (x - 100) * u, cy + (y - 100) * u

    def polar(r: float, a: float) -> tuple[float, float]:
        return cx + r * u * math.cos(a), cy + r * u * math.sin(a)

    draw.circle_filled(cx, cy, 98 * u, FACE)
    draw.circle(cx, cy, 97 * u, (1, 1, 1, 0.22), thickness=1.5 * u)
    draw.ring_filled(cx, cy, 91 * u, 94 * u, gauge_angle(REDLINE), gauge_angle(MAX_RPM), ACCENT)
    for v in range(0, MAX_RPM + 1, 250):
        a = gauge_angle(v)
        major = v % 1000 == 0
        x0, y0 = polar(89, a)
        x1, y1 = polar(77 if major else 84, a)
        draw.line(x0, y0, x1, y1, draw.WHITE if major else (1, 1, 1, 0.6), 2 * u if major else u)
        if major:
            lx, ly = polar(64, a)
            draw.text(lx, ly, str(v // 1000), size=12 * u, align="center", valign="middle")
    draw.text(*at(100, 76), "x1000 r/min", color=(1, 1, 1, 0.65), size=7.5 * u, align="center", valign="middle")
    shift = view["rpm"] >= REDLINE
    draw.circle_filled(*at(100, 50), 5 * u, ACCENT if shift else draw.rgba(255, 59, 48, 46))
    draw.rect_filled(*at(86, 110), *at(114, 142), (0, 0, 0, 0.45), rounding=4 * u)
    draw.rect(*at(86, 110), *at(114, 142), (1, 1, 1, 0.5), rounding=4 * u, thickness=1.5 * u)
    draw.text(*at(100, 126.5), view["gear"], size=24 * u, align="center", valign="middle")
    a = gauge_angle(view["rpm"]) + math.pi / 2      # rotation of the up-pointing needle
    c, s = math.cos(a), math.sin(a)
    draw.convex_poly_filled([(cx + ((x - 100) * c - (y - 100) * s) * u, cy + ((x - 100) * s + (y - 100) * c) * u)
                             for x, y in NEEDLE], ACCENT)
    draw.circle_filled(cx, cy, 6 * u, FACE)
    draw.circle(cx, cy, 6 * u, ACCENT, thickness=2.5 * u)
