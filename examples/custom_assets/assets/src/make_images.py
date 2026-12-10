"""Draws the example's two images from scratch (no game data): a 32x32 ring for the loading-screen spinner and a
64x64 badge. Deterministic; standard library only. Run: python make_images.py (writes next to this file)."""
import math
import os
import struct
import zlib


def png(path, w, h, pixel):
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            raw.extend(pixel(x, y))
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    data += chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    with open(path, "wb") as fh:
        fh.write(data)


def spinner(x, y):
    # a ring with a bright arc, magenta so the replacement is unmistakable on screen
    dx, dy = x - 15.5, y - 15.5
    r = math.hypot(dx, dy)
    a = (math.atan2(dy, dx) + math.pi) / (2 * math.pi)
    if 9 <= r <= 14:
        v = int(80 + 175 * a)
        return (v, 0, v, 255)
    return (0, 0, 0, 0)


def badge(x, y):
    # a square badge: green field, white diagonal stripes, dark border
    if x < 3 or y < 3 or x > 60 or y > 60:
        return (20, 30, 20, 255)
    if (x + y) // 6 % 2 == 0:
        return (240, 240, 240, 255)
    return (30, 160, 70, 255)


if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    png(os.path.join(here, "spinner.png"), 32, 32, spinner)
    png(os.path.join(here, "badge.png"), 64, 64, badge)
    print("wrote spinner.png, badge.png")
