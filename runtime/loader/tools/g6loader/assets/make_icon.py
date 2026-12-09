"""Render the adjacent original SVG into Windows icon assets using Pillow.

Run: python -I make_icon.py
Dependency: python -m pip install --user pillow
Supports the small, documented SVG subset used by icon.svg, with no native
SVG/Cairo dependencies. Geometry, gradients, colors and detail flags are read
from the SVG itself. Small sizes omit data-detail elements intentionally.
"""
from __future__ import annotations

import io
from pathlib import Path
import re
import site
import struct
import sys
import xml.etree.ElementTree as ET

# -I excludes the user site. Add only its explicit location for the permitted
# --user Pillow installation; never add the working directory to sys.path.
try:
    from PIL import Image, ImageColor, ImageDraw
except ModuleNotFoundError:
    sys.path.append(site.getusersitepackages())
    from PIL import Image, ImageColor, ImageDraw

ROOT = Path(__file__).resolve().parent
SIZES = (16, 24, 32, 48, 64, 256)
NS = "{http://www.w3.org/2000/svg}"


def path_points(data: str, scale: float) -> list[tuple[float, float]]:
    """Flatten absolute M/L/C/Z paths, sampling cubic curves densely."""
    tokens = re.findall(r"[MLCZ]|[-+]?(?:\d*\.\d+|\d+)", data)
    points = []
    pos = 0
    current = (0.0, 0.0)
    while pos < len(tokens):
        command = tokens[pos]
        pos += 1
        if command in ("M", "L"):
            current = (float(tokens[pos]), float(tokens[pos + 1]))
            pos += 2
            points.append(current)
        elif command == "C":
            values = list(map(float, tokens[pos:pos + 6]))
            pos += 6
            start = current
            a, b, end = tuple(values[:2]), tuple(values[2:4]), tuple(values[4:])
            for step in range(1, 65):
                t = step / 64
                u = 1 - t
                points.append(tuple(u**3 * start[k] + 3*u*u*t*a[k]
                                    + 3*u*t*t*b[k] + t**3*end[k]
                                    for k in (0, 1)))
            current = end
        elif command == "Z":
            pass
        else:
            raise ValueError(f"Unsupported SVG path command: {command}")
    return [(x * scale, y * scale) for x, y in points]


def render(svg: ET.Element, size: int) -> Image.Image:
    # Four-times supersampling makes the tile edge and vector curves smooth.
    side = size * 4
    scale = side / 256
    canvas = Image.new("RGBA", (side, side))
    gradients = {g.attrib["id"]: g for g in svg.iter(NS + "linearGradient")}

    def draw_node(node: ET.Element):
        tag = node.tag.removeprefix(NS)
        if node.get("data-detail") == "true" and size <= 24:
            return
        if tag == "defs":
            return
        if tag in ("svg", "g"):
            for child in node:
                draw_node(child)
            return
        mask = Image.new("L", (side, side))
        draw = ImageDraw.Draw(mask)
        number = lambda name, default="0": float(node.get(name, default)) * scale
        if tag == "rect":
            x, y = number("x"), number("y")
            w, h = number("width"), number("height")
            bbox = (x, y, x+w, y+h)
            draw.rounded_rectangle(bbox, radius=number("rx"), fill=255)
        elif tag in ("circle", "ellipse"):
            x, y = number("cx"), number("cy")
            rx = number("r") if tag == "circle" else number("rx")
            ry = number("r") if tag == "circle" else number("ry")
            bbox = (x-rx, y-ry, x+rx, y+ry)
            draw.ellipse(bbox, fill=255)
        elif tag == "path":
            draw.polygon(path_points(node.attrib["d"], scale), fill=255)
            bbox = mask.getbbox()
        else:
            raise ValueError(f"Unsupported SVG element: {tag}")
        fill = node.attrib["fill"]
        if fill.startswith("url(#"):
            gradient = gradients[fill[5:-1]]
            stops = [(float(s.attrib["offset"]), ImageColor.getrgb(s.attrib["stop-color"]))
                     for s in gradient]
            paint = Image.new("RGBA", (side, side))
            painter = ImageDraw.Draw(paint)
            for y in range(side):
                t = max(0, min(1, (y-bbox[1]) / (bbox[3]-bbox[1])))
                lo, hi = stops[0], stops[-1]
                for a, b in zip(stops, stops[1:]):
                    if a[0] <= t <= b[0]:
                        lo, hi = a, b
                        break
                fraction = (t-lo[0]) / (hi[0]-lo[0])
                color = tuple(round(a+(b-a)*fraction) for a, b in zip(lo[1], hi[1]))
                painter.line((0, y, side, y), fill=color+(255,))
        else:
            paint = Image.new("RGBA", (side, side), fill)
        opacity = float(node.get("opacity", "1"))
        if opacity != 1:
            mask = mask.point(lambda v: round(v * opacity))
        paint.putalpha(mask)
        canvas.alpha_composite(paint)

    draw_node(svg)
    return canvas.resize((size, size), Image.Resampling.LANCZOS)


def write_ico(images: dict[int, Image.Image]):
    # PNG entries preserve full alpha, including the required 256px PNG entry.
    # Modern Windows supports PNG-compressed images at every ICO size.
    entries, payloads = [], []
    offset = 6 + 16 * len(SIZES)
    for size in SIZES:
        buffer = io.BytesIO()
        images[size].save(buffer, format="PNG")
        payload = buffer.getvalue()
        dimension = size if size < 256 else 0
        entries.append(struct.pack("<BBBBHHII", dimension, dimension, 0, 0,
                                   1, 32, len(payload), offset))
        payloads.append(payload)
        offset += len(payload)
    (ROOT / "icon.ico").write_bytes(struct.pack("<HHH", 0, 1, len(SIZES))
                                    + b"".join(entries) + b"".join(payloads))


def main():
    svg = ET.parse(ROOT / "icon.svg").getroot()
    assert svg.attrib["viewBox"] == "0 0 256 256"
    images = {size: render(svg, size) for size in SIZES}
    images[256].save(ROOT / "icon-256.png")
    write_ico(images)
    preview = ROOT / "preview"
    preview.mkdir(exist_ok=True)
    for size in (16, 32, 256):
        images[size].save(preview / f"icon-{size}.png")
        images[size].resize((256, 256), Image.Resampling.NEAREST).save(
            preview / f"icon-{size}-enlarged.png")
    with Image.open(ROOT / "icon.ico") as ico:
        sizes = sorted(ico.ico.sizes())
        assert sizes == [(s, s) for s in SIZES], sizes
        for size in SIZES:
            decoded = ico.ico.getimage((size, size))
            assert decoded.mode == "RGBA" and decoded.size == (size, size)
    with Image.open(ROOT / "icon-256.png") as png:
        assert png.size == (256, 256) and png.mode == "RGBA"
        corners = [(0, 0), (255, 0), (0, 255), (255, 255)]
        assert all(png.getpixel(p)[3] == 0 for p in corners)
    data = (ROOT / "icon.ico").read_bytes()
    final_entry = struct.unpack_from("<BBBBHHII", data, 6 + 16 * 5)
    assert data[final_entry[-1]:final_entry[-1]+8] == b"\x89PNG\r\n\x1a\n"
    print("ICO sizes:", sizes)
    print("PNG: 256x256 RGBA; all four corners transparent; 256px ICO entry is PNG")
    for name in ("icon.svg", "icon-256.png", "icon.ico", "make_icon.py"):
        print(f"{name}: {(ROOT / name).stat().st_size:,} bytes")


if __name__ == "__main__":
    main()
