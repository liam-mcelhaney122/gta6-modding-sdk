"""The draw layer's engine in pure Python: a line-by-line port of runtime/src/g6_draw_engine.h together with the
recording backend of gta6mod_mock.dll (runtime/src/mock_backend.c, "mock draw"). ``gta6mod.draw.PyDraw`` (the
draw layer of ``MockBackend``) runs on it.

What is the same as the C mock: the canvas checks (alpha 0 and off-canvas rectangles draw nothing), the item budget,
image handles and their generations, the text-image cache with its expiry and eviction, delayed releases, the mock's
texture numbering and the transcript format, float32 arithmetic included:

    rect X Y W H #RRGGBBAA
    text "..." X Y W H
    image N X Y W H #RRGGBBAA [uv U0 V0 U1 V1] [rot DEG]
    layer N

What is not: text is not rasterised. Its size is an estimate (0.4 of the pixel height per character, one pixel height
per line, plus the C rasteriser's margin and shadow), so the X / W / H of ``text`` lines and the results of
``text_size`` differ from the C mock, which measures with Windows GDI. Checks of exact text sizes belong on the C mock
(``runtime.use_cabi(gta6mod_mock.dll)``).
"""
from __future__ import annotations

import math
import struct

OK, INVALID_ARG, NOT_ON_SCRIPT_THREAD, NOT_IMPLEMENTED, INTERNAL = 0, 1, 5, 8, 100

CANVAS_W, CANVAS_H = 1920.0, 1080.0
MAX_IMAGES = 1024
MAX_TEXT_CACHE = 512
MAX_SIDE = 4096
MAX_TEXT_BYTES = 1024
RELEASE_DELAY = 4
TEXT_TTL = 120
GAME_LIST_SIZE = 400
DEFAULT_ITEMS = 200
DEFAULT_FONT = "Segoe UI"
DEFAULT_HEIGHT = 32.0
MIN_PX, MAX_PX = 6, 512

TEXT_LEFT, TEXT_CENTER, TEXT_RIGHT, TEXT_SHADOW, TEXT_ITALIC = 0x0, 0x1, 0x2, 0x4, 0x8
CAP_RECT, CAP_IMAGE, CAP_TEXT = 0x1, 0x2, 0x4

MARGIN = 1                 # g6_text_raster.h G6TR_MARGIN
MOCK_TEXTURES = 1024       # mock_backend.c MOCK_DRAW_TEXTS
MOCK_TEXT_BYTES = 95       # mock_tex.text[96]: the transcript keeps the first 95 bytes of a text

FREE, LIVE, DOOMED = 0, 1, 2
_F32 = struct.Struct("<f")


def f32(v: float) -> float:
    """``v`` rounded to a C float, as the C engine computes."""
    try:
        return _F32.unpack(_F32.pack(v))[0]
    except OverflowError:
        return math.copysign(math.inf, v)


def finite(v: float) -> bool:
    return math.isfinite(v)


class Quad:
    __slots__ = ("cx", "cy", "w", "h", "heading", "u0", "v0", "u1", "v1", "color")

    def __init__(self) -> None:
        self.cx = self.cy = self.w = self.h = self.heading = 0.0
        self.u0, self.v0, self.u1, self.v1 = 0.0, 0.0, 1.0, 1.0
        self.color = (0, 0, 0, 0)


def unpack(c: int) -> tuple[int, int, int, int]:
    return (c >> 24) & 0xFF, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF


def place(x: float, y: float, w: float, h: float, rot_deg: float) -> Quad | None:
    """g6de_place: canvas rectangle (top-left, size) -> quad; None when it would draw nothing."""
    if not (finite(x) and finite(y) and finite(w) and finite(h) and finite(rot_deg)):
        return None
    if not w > 0.0 or not h > 0.0:
        return None
    if w > 1.0e6 or h > 1.0e6 or abs(x) > 1.0e6 or abs(y) > 1.0e6:
        return None
    if rot_deg == 0.0 and (f32(x + w) <= 0.0 or f32(y + h) <= 0.0 or x >= CANVAS_W or y >= CANVAS_H):
        return None
    q = Quad()
    q.cx = f32(f32(x + f32(w * 0.5)) / CANVAS_W)
    q.cy = f32(f32(y + f32(h * 0.5)) / CANVAS_H)
    q.w = f32(w / CANVAS_W)
    q.h = f32(h / CANVAS_H)
    q.heading = f32(rot_deg * f32(0.017453292519943295))
    return q


class _Slot:
    __slots__ = ("state", "gen", "is_text", "tex", "w", "h", "last_queued", "doomed_at")

    def __init__(self) -> None:
        self.state, self.gen, self.is_text, self.tex = FREE, 1, False, 0
        self.w = self.h = 0
        self.last_queued: int | None = None   # None = never (UINT64_MAX in C)
        self.doomed_at = 0


class _TextEntry:
    __slots__ = ("key", "image", "cw", "ch", "last_used")

    def __init__(self) -> None:
        self.key = None
        self.image = 0
        self.cw = self.ch = 0.0
        self.last_used = 0


class Font:
    __slots__ = ("family", "px", "weight", "flags", "shadow_px")

    def __init__(self, family: str, px: int, weight: int, flags: int, shadow_px: int) -> None:
        self.family, self.px, self.weight, self.flags, self.shadow_px = family, px, weight, flags, shadow_px


class Engine:
    """g6de_engine over the mock's recording backend. ``style`` arguments are ``(font, height, weight, flags)``
    tuples (the fields of g6_draw_text_style) or None for all defaults."""

    def __init__(self, max_items: int = 0) -> None:
        self.frame = 0
        self.lines: list[str] = []
        self.live = 0                                  # textures created and not released (g6_mock_draw_live_images)
        self._tex: list[tuple[int, int, str] | None] = [None] * MOCK_TEXTURES
        self._pending_text = ""
        self.init(max_items)

    # ---------------------------------------------------------------- setup (g6de_init, g6de_set_screen)
    def init(self, max_items: int = 0) -> None:
        if max_items == 0:
            max_items = DEFAULT_ITEMS
        self.max_items = min(max_items, GAME_LIST_SIZE - 20)
        self.used = 0
        self.layer = -1
        self.images = [_Slot() for _ in range(MAX_IMAGES)]
        self.text = [_TextEntry() for _ in range(MAX_TEXT_CACHE)]
        self._text_index: dict = {}
        self.stats = dict(queued=0, dropped_budget=0, dropped_backend=0, created=0, released=0, create_failed=0,
                          text_hits=0, text_misses=0, leaked=0)
        self.set_screen(1920, 1080)

    def set_screen(self, pw: int, ph: int) -> None:
        if pw < 320 or ph < 200 or pw > 16384 or ph > 16384:
            pw, ph = 1920, 1080
        self.pixel_w, self.pixel_h = int(pw), int(ph)
        self.scale = f32(max(self.pixel_h / CANVAS_H, 1.0))   # never under 1: see g6de_set_screen

    # ---------------------------------------------------------------- the mock's recording backend
    def _line(self, text: str) -> None:
        self.lines.append(text)

    def _be_create(self, w: int, h: int) -> int:
        for i in range(MOCK_TEXTURES):
            if self._tex[i] is None:
                self._tex[i] = (w, h, self._pending_text)
                self._pending_text = ""
                self.live += 1
                return i + 1
        return 0

    def _be_release(self, tex: int) -> None:
        if 1 <= tex <= MOCK_TEXTURES and self._tex[tex - 1] is not None:
            self._tex[tex - 1] = None
            self.live -= 1

    def _be_queue(self, tex: int, q: Quad) -> bool:
        w, h = q.w * 1920.0, q.h * 1080.0
        x, y = q.cx * 1920.0 - w * 0.5, q.cy * 1080.0 - h * 0.5
        r, g, b, a = q.color
        if not tex:
            self._line(f"rect {x:.1f} {y:.1f} {w:.1f} {h:.1f} #{r:02X}{g:02X}{b:02X}{a:02X}")
        elif self._tex[tex - 1] is not None and self._tex[tex - 1][2]:
            self._line(f'text "{self._tex[tex - 1][2]}" {x:.1f} {y:.1f} {w:.1f} {h:.1f}')
        else:
            extra = ""
            if q.u0 != 0.0 or q.v0 != 0.0 or q.u1 != 1.0 or q.v1 != 1.0:
                extra = f" uv {q.u0:.3f} {q.v0:.3f} {q.u1:.3f} {q.v1:.3f}"
            if q.heading != 0.0:
                extra += f" rot {q.heading * 57.29577951308232:.1f}"
            self._line(f"image {tex} {x:.1f} {y:.1f} {w:.1f} {h:.1f} #{r:02X}{g:02X}{b:02X}{a:02X}{extra}")
        return True

    def _be_raster(self, text: str, f: Font, measure_only: bool) -> tuple[int, int]:
        """An estimate of the GDI size (see the module docstring)."""
        if not measure_only:
            raw = text.encode("utf-8")[:MOCK_TEXT_BYTES]
            self._pending_text = raw.decode("utf-8", "replace")
        lines = text.split("\n")
        tw = max(1, max(math.ceil(len(line) * f.px * 0.4) for line in lines))
        th = f.px * len(lines)
        shadow = max(f.shadow_px, 0)
        return tw + 2 * MARGIN + shadow, th + 2 * MARGIN + shadow

    # ---------------------------------------------------------------- images
    def lookup(self, handle: int) -> _Slot | None:
        idx = handle & 0xFFFF
        if idx == 0 or idx > MAX_IMAGES:
            return None
        im = self.images[idx - 1]
        if im.state != LIVE or im.gen != (handle >> 16) & 0xFFFF:
            return None
        return im

    def _doom(self, im: _Slot) -> None:
        if im.state != LIVE:
            return
        im.state = DOOMED
        im.doomed_at = self.frame

    def collect(self, force: bool = False) -> None:
        for im in self.images:
            if im.state != DOOMED:
                continue
            recent = im.last_queued is not None and im.last_queued + RELEASE_DELAY > self.frame
            if recent and not force:
                continue
            if recent and force:
                self.stats["leaked"] += 1
            elif im.tex:
                self._be_release(im.tex)
                self.stats["released"] += 1
            im.tex = 0
            im.state = FREE
            im.gen = (im.gen + 1) & 0xFFFF or 1

    def image_create(self, w: int, h: int, data_ok: bool, stride: int, is_text: bool = False) -> tuple[int, int]:
        if not data_ok or w == 0 or h == 0 or w > MAX_SIDE or h > MAX_SIDE:
            return INVALID_ARG, 0
        if stride == 0:
            stride = w * 4
        if stride < w * 4:
            return INVALID_ARG, 0
        idx = self._free_slot()
        if idx is None:
            self.collect(False)
            idx = self._free_slot()
            if idx is None:
                return INTERNAL, 0
        tex = self._be_create(w, h)
        if not tex:
            self.stats["create_failed"] += 1
            return INTERNAL, 0
        s = self.images[idx]
        s.state, s.is_text, s.tex, s.w, s.h = LIVE, is_text, tex, w, h
        s.last_queued, s.doomed_at = None, 0
        self.stats["created"] += 1
        return OK, (s.gen << 16) | (idx + 1)

    def _free_slot(self) -> int | None:
        for i, s in enumerate(self.images):
            if s.state == FREE:
                return i
        return None

    def image_destroy(self, handle: int) -> int:
        im = self.lookup(handle)
        if im is None or im.is_text:
            return INVALID_ARG
        self._doom(im)
        return OK

    # ---------------------------------------------------------------- frame
    def frame_begin(self, frame: int) -> None:
        self.frame = frame
        self.used = 0
        self.layer = -1
        for t in self.text:
            if t.key is not None and t.last_used + TEXT_TTL < frame:
                im = self.lookup(t.image)
                if im is not None:
                    self._doom(im)
                self._clear_text(t)
        self.collect(False)

    def items_left(self) -> int:
        return self.max_items - self.used if self.used < self.max_items else 0

    def _queue(self, tex: int, q: Quad) -> int:
        if self.used >= self.max_items:
            self.stats["dropped_budget"] += 1
            return INTERNAL
        if not self._be_queue(tex, q):
            self.stats["dropped_backend"] += 1
            return INTERNAL
        self.used += 1
        self.stats["queued"] += 1
        return OK

    # ---------------------------------------------------------------- drawing
    def rect(self, x: float, y: float, w: float, h: float, rgba: int) -> int:
        if not (finite(x) and finite(y) and finite(w) and finite(h)):
            return INVALID_ARG
        if rgba & 0xFF == 0:
            return OK
        q = place(x, y, w, h, 0.0)
        if q is None:
            return OK if (w > 0.0 and h > 0.0) else INVALID_ARG
        q.color = unpack(rgba)
        return self._queue(0, q)

    def sprite(self, handle: int, x: float, y: float, w: float, h: float, u0: float, v0: float, u1: float, v1: float,
               rot: float, tint: int) -> int:
        im = self.lookup(handle)
        if im is None:
            return INVALID_ARG
        if not (finite(u0) and finite(v0) and finite(u1) and finite(v1)):
            return INVALID_ARG
        if not (finite(x) and finite(y) and finite(w) and finite(h) and finite(rot)):
            return INVALID_ARG
        if tint & 0xFF == 0:
            return OK
        q = place(x, y, w, h, rot)
        if q is None:
            return OK if (w > 0.0 and h > 0.0) else INVALID_ARG
        q.u0, q.v0, q.u1, q.v1 = u0, v0, u1, v1
        q.color = unpack(tint)
        st = self._queue(im.tex, q)
        if st == OK:
            im.last_queued = self.frame
        return st

    def image(self, handle: int, x: float, y: float, w: float, h: float, tint: int) -> int:
        return self.sprite(handle, x, y, w, h, 0.0, 0.0, 1.0, 1.0, 0.0, tint)

    # ---------------------------------------------------------------- text
    def font_of(self, style) -> tuple[Font, int] | None:
        height, weight, flags, family = DEFAULT_HEIGHT, 400, 0, DEFAULT_FONT
        if style is not None:
            font, s_height, s_weight, s_flags = style
            s_height = f32(s_height)
            if not finite(s_height):
                return None
            if s_height > 0.0:
                height = s_height
            if s_weight:
                weight = s_weight
            flags = s_flags
            if font:
                family = font
        if weight < 100 or weight > 900:
            return None
        if len(family.encode("utf-8")) >= 64:
            return None
        px = f32(height * self.scale)
        if px < MIN_PX:
            px = float(MIN_PX)
        if px > MAX_PX:
            return None
        shadow = 0
        if flags & TEXT_SHADOW:
            shadow = max(1, int(f32(f32(2.0 * self.scale) + 0.5)))
        f = Font(family, int(f32(px + 0.5)), weight, flags & (TEXT_ITALIC | TEXT_SHADOW | TEXT_CENTER | TEXT_RIGHT),
                 shadow)
        return f, flags & (TEXT_CENTER | TEXT_RIGHT)

    @staticmethod
    def text_ok(s: str) -> bool:
        n = len(s.encode("utf-8"))
        return 0 < n <= MAX_TEXT_BYTES and "\0" not in s

    def text_size(self, s: str, style) -> tuple[int, float, float]:
        fa = self.font_of(style) if self.text_ok(s) else None
        if fa is None:
            return INVALID_ARG, 0.0, 0.0
        w, h = self._be_raster(s, fa[0], True)
        return OK, f32(w / self.scale), f32(h / self.scale)

    def _clear_text(self, t: _TextEntry) -> None:
        if t.key is not None:
            self._text_index.pop(t.key, None)
        t.key, t.image, t.cw, t.ch, t.last_used = None, 0, 0.0, 0.0, 0

    def _text_slot(self) -> _TextEntry | None:
        oldest = None
        for t in self.text:
            if t.key is None:
                return t
            if t.last_used + 1 < self.frame and (oldest is None or t.last_used < oldest.last_used):
                oldest = t
        if oldest is not None:   # evict the least recently drawn entry (not drawn in this or the previous frame)
            im = self.lookup(oldest.image)
            if im is not None:
                self._doom(im)
            self._clear_text(oldest)
        return oldest

    @staticmethod
    def _left(x: float, cw: float, align: int) -> float:
        if align == TEXT_CENTER:
            return f32(x - f32(cw * 0.5))
        if align == TEXT_RIGHT:
            return f32(x - cw)
        return x

    def text_draw(self, s: str, x: float, y: float, rgba: int, style) -> int:
        if not self.text_ok(s) or not finite(x) or not finite(y):
            return INVALID_ARG
        fa = self.font_of(style)
        if fa is None:
            return INVALID_ARG
        f, align = fa
        if rgba & 0xFF == 0:
            return OK
        if self.items_left() == 0:
            self.stats["dropped_budget"] += 1
            return INTERNAL
        key = (s, f.family, f.px, f.weight, f.flags, f.shadow_px, rgba)
        t = self._text_index.get(key)
        if t is not None and self.lookup(t.image) is None:
            self._clear_text(t)
            t = None
        if t is not None:
            self.stats["text_hits"] += 1
        else:
            self.stats["text_misses"] += 1
            bw, bh = self._be_raster(s, f, False)
            cs, img = self.image_create(bw, bh, True, bw * 4, True)
            cw, ch = f32(bw / self.scale), f32(bh / self.scale)
            if cs != OK:
                return cs
            t = self._text_slot()
            if t is None:   # every entry was drawn this frame: draw once, uncached
                im = self.lookup(img)
                st2 = self.image(img, self._left(x, cw, align), y, cw, ch, 0xFFFFFFFF)
                if im is not None:
                    self._doom(im)
                return st2
            t.key, t.image, t.cw, t.ch = key, img, cw, ch
            self._text_index[key] = t
        t.last_used = self.frame
        return self.image(t.image, self._left(x, t.cw, align), y, t.cw, t.ch, 0xFFFFFFFF)

    # ---------------------------------------------------------------- teardown
    def shutdown(self) -> None:
        for im in self.images:
            self._doom(im)
        for t in self.text:
            self._clear_text(t)
        self.collect(True)
