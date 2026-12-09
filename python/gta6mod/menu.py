"""gta6mod.menu: a game-style mod menu drawn by the game itself (gta6mod.draw), driven by keyboard or pad (the input
layer's actions). A port of the C++ gta6mod/menu.hpp: same controls, key repeat, layout and colours, so on the C mock
it draws the same transcript line for line. Luau: @gta6/menu. Docs: sdk/docs/draw_python_luau.md.

    from gta6mod.game import Mod

    m = Mod("trainer")
    menu = m.menu("My Trainer")              # the menu's keys are registered now and released when the mod stops
    god, speed, weather = False, 1.0, 0

    @m.loop
    def show_menu():                         # every tick
        global god, speed, weather
        if not menu.begin():                 # False while the menu is closed (F4 or RB + D-pad left opens it)
            return
        god = menu.toggle("God mode", god, "You take no damage")
        if menu.button("Heal"):
            heal()
        speed = menu.slider("Speed", speed, 0.5, 3.0, 0.25)
        weather = menu.choice("Weather", weather, ["Sunny", "Rain", "Fog"])
        if menu.submenu("Vehicles"):         # True while that page is the one shown
            if menu.button("Spawn a car"):
                spawn()
            menu.end_submenu()               # only after a submenu() that returned True
        menu.end()                           # draws the menu

Python has no references, so value rows return the new value (the C++ ones change it in place and return whether
it changed): ``god = menu.toggle("God mode", god)``. ``button`` returns True on the tick it is chosen.

Controls (defaults; players can rebind them in gta6mod_input.ini under the action names
``menu.<title as a slug>.open|up|down|left|right|select|back``):
  open/close  F4, or RB + D-pad left        up / down   arrows, Num8 / Num2, D-pad
  change      Left / Right, Num4 / Num6, D-pad   select   Enter, Num5, A        back   Backspace, Num0, B
While the menu is open those keys are held back from the game (claims; needs LarpCity's input page, else the game
sees them too). Rows are built fresh every tick, so the menu always shows your current values.
"""
from __future__ import annotations

from dataclasses import dataclass

from . import draw as _d
from .draw import Color, Draw, TextStyle
from .input import InputError

__all__ = ["Menu", "MenuStyle"]

_OPEN, _UP, _DOWN, _LEFT, _RIGHT, _SELECT, _BACK = range(7)
_ACTIONS = 7
_NONE, _FIRST, _REPEAT = 0, 1, 2
_MARK_NONE, _MARK_ON, _MARK_OFF = 0, 1, 2
_NAMES = ("open", "up", "down", "left", "right", "select", "back")
_BINDS = ("KEY_F4, PAD_RB+PAD_LEFT", "KEY_UP, KEY_NUM8, PAD_UP, PAD_LS_UP>0.60",
          "KEY_DOWN, KEY_NUM2, PAD_DOWN, PAD_LS_DOWN>0.60", "KEY_LEFT, KEY_NUM4, PAD_LEFT, PAD_LS_LEFT>0.60",
          "KEY_RIGHT, KEY_NUM6, PAD_RIGHT, PAD_LS_RIGHT>0.60", "KEY_ENTER, KEY_NUM5, PAD_A",
          "KEY_BACKSPACE, KEY_NUM0, PAD_B")
_DIGITAL = 0


@dataclass
class MenuStyle:
    x: float = 80.0                  # top-left corner on the 1920 x 1080 canvas
    y: float = 80.0
    width: float = 480.0
    visible_rows: int = 10           # rows shown at once; the list scrolls past that
    accent: Color = Color.hex(0x2F6FB0)               # header bar
    background: Color = Color(10, 10, 14, 190)
    highlight: Color = Color(240, 240, 240, 235)
    text: Color = _d.white
    selected_text: Color = Color(20, 20, 24)
    dim_text: Color = Color(200, 200, 200)
    font: str | None = None          # None = Segoe UI


class _Row:
    __slots__ = ("label", "value", "description", "mark")

    def __init__(self, label: str, value: str, description: str, mark: int) -> None:
        self.label, self.value, self.description, self.mark = label, value, description, mark


def _slug(s: str) -> str:
    """As menu.hpp: ASCII letters and digits lower-cased, every other run of bytes one '_' (C locale isalnum)."""
    o = ""
    for byte in str(s).encode("utf-8"):
        c = chr(byte)
        if byte < 128 and c.isalnum():
            o += c.lower()
        elif o and o[-1] != "_":
            o += "_"
    o = o.rstrip("_")
    return o[:40] if o else "menu"


def _upper(s: str) -> str:
    """ASCII upper case only, as std::toupper in the C locale (and Luau's string.upper)."""
    return "".join(chr(ord(c) - 32) if "a" <= c <= "z" else c for c in s)


def _arrows(v: str) -> str:
    return f"< {v} >"


class Menu:
    # Layout constants (canvas units) and key repeat, as menu.hpp.
    HEADER_H, SUBTITLE_H, ROW_H, PAD, FOOTER_H = 84.0, 38.0, 42.0, 16.0, 40.0
    REPEAT_DELAY_MS, REPEAT_EVERY_MS = 400, 90

    def __init__(self, title: str, style: MenuStyle | None = None, backend=None) -> None:
        """``backend``: the runtime backend to draw and read keys through (default: the current runtime's).
        Registers the seven menu actions; call ``release()`` when done (``Mod.menu`` does it when the mod stops)."""
        if backend is None:
            from . import runtime as _rt
            backend = _rt.current().backend
        self._draw = Draw(getattr(backend, "draw", None))
        self._in = getattr(backend, "input", None)
        self._title = str(title)
        self.style = style if style is not None else MenuStyle()
        self._act = [0] * _ACTIONS
        self._next_repeat = [0] * _ACTIONS
        self._open = False
        self._path: list[str] = []          # open pages below the main page
        self._sels: list[int] = [0]         # selected row per open page (main first)
        self._building: list[str] = []      # the page the rows being added belong to
        self._rows: list[_Row] = []         # rows of the shown page, this tick
        self._count = self._last_count = self._top = self._step = 0
        self._accept = self._back = False
        self._pending_open: str | None = None
        if self._in is None:
            return
        prefix = "menu." + _slug(self._title)
        for i in range(_ACTIONS):
            name = f"{prefix}.{_NAMES[i]}"
            try:
                self._act[i] = self._in.register(name, _DIGITAL, _BINDS[i], f"{self._title} menu: {_NAMES[i]}")
            except InputError:
                self._act[i] = self._in.find(name)

    # ---- state
    @property
    def title(self) -> str:
        return self._title

    def is_open(self) -> bool:
        return self._open

    def set_open(self, open_: bool) -> None:
        open_ = bool(open_)
        if open_ == self._open:
            return
        self._open = open_
        self._claim(open_)
        if open_:
            self._path.clear()
            self._sels = [0]
            self._top = 0
            self._last_count = 0

    def release(self) -> None:
        """Gives the menu's keys back (claims off) and unregisters its actions. The menu does nothing afterwards."""
        if self._in is not None:
            self._claim(False)
            for i, a in enumerate(self._act):
                if a:
                    self._in.unregister(a)
                self._act[i] = 0
        self._in = None

    # ---- per tick
    def begin(self) -> bool:
        """Reads the controls. Returns True while the menu is open: then add rows and call ``end()``."""
        self._rows = []
        self._building = []
        self._count = 0
        self._accept = self._back = False
        self._step = 0
        self._pending_open = None
        if self._in is None:
            return self._open
        if self._pressed(_OPEN) == _FIRST:
            self.set_open(not self._open)
            return False   # the menu shows from the next tick on, so the opening keys do nothing else
        if not self._open:
            return False
        if not self._sels:
            self._sels = [0]
        n = self._last_count
        if n > 0:
            if self._pressed(_UP) != _NONE:
                sel = self._sels[-1]
                self._sels[-1] = n - 1 if sel <= 0 else sel - 1
            if self._pressed(_DOWN) != _NONE:
                sel = self._sels[-1]
                self._sels[-1] = 0 if sel >= n - 1 else sel + 1
        if self._pressed(_LEFT) != _NONE:
            self._step = -1
        if self._pressed(_RIGHT) != _NONE:
            self._step = +1
        self._accept = self._pressed(_SELECT) == _FIRST
        self._back = self._pressed(_BACK) == _FIRST
        return True

    def button(self, label: str, description: str = "") -> bool:
        """A row that does something when selected. True on the tick it is chosen."""
        if not self._add(label, "", description):
            return False
        return self._is_selected() and self._accept

    def toggle(self, label: str, value: bool, description: str = "") -> bool:
        """On / Off. Select, Left or Right flips it. Returns the new value."""
        on = bool(value)
        if not self._add(label, "On" if on else "Off", description, _MARK_ON if on else _MARK_OFF):
            return value
        if not self._is_selected() or not (self._accept or self._step != 0):
            return value
        on = not on
        self._rows[-1].value = "On" if on else "Off"
        self._rows[-1].mark = _MARK_ON if on else _MARK_OFF
        return on

    def slider(self, label: str, value, minimum, maximum, step=1, format: str | None = None,
               description: str = ""):
        """A number changed with Left / Right by ``step``, kept in [minimum, maximum]. Returns the new value.
        All ints (and no ``format``): a whole-number slider shown as is; otherwise shown with ``format``
        (printf style, default "%.2f")."""
        nums = (value, minimum, maximum, step)
        if format is None and all(isinstance(v, int) and not isinstance(v, bool) for v in nums):
            shown = str
        else:
            fmt = format if format is not None else "%.2f"
            value, minimum, maximum, step = (float(v) for v in nums)
            shown = lambda v: fmt % v  # noqa: E731
        if not self._add(label, _arrows(shown(value)), description):
            return value
        if not self._is_selected() or self._step == 0:
            return value
        if minimum > maximum:
            minimum, maximum = maximum, minimum
        new = min(max(value + self._step * step, minimum), maximum)
        self._rows[-1].value = _arrows(shown(new))
        return new

    def choice(self, label: str, index: int, options, description: str = "") -> int:
        """One of several options (a list of names); Left / Right cycles. Returns the new index (0-based)."""
        opts = [str(o) for o in options]
        n = len(opts)
        if n == 0:
            return index
        index = min(max(int(index), 0), n - 1)
        if not self._add(label, _arrows(opts[index]), description):
            return index
        if not self._is_selected() or self._step == 0:
            return index
        index = (index + self._step + n) % n
        self._rows[-1].value = _arrows(opts[index])
        return index

    def info(self, label: str, value) -> None:
        """A row showing a value; selecting it does nothing."""
        self._add(label, str(value), "")

    def submenu(self, label: str, description: str = "") -> bool:
        """A row that opens a page. Returns True while that page is the one shown: add its rows, then call
        ``end_submenu()``."""
        label = str(label)
        if self._add(label, ">", description) and self._is_selected() and self._accept:
            self._pending_open = label
        self._building.append(label)
        if self._path_starts_with(self._building):
            return True
        self._building.pop()
        return False

    def end_submenu(self) -> None:
        if self._building:
            self._building.pop()

    def end(self) -> None:
        """Navigation and drawing. Call once after the rows (only when ``begin()`` returned True)."""
        if not self._open:
            return
        self._last_count = self._count
        if self._count > 0:
            self._sels[-1] = min(max(self._sels[-1], 0), self._count - 1)
        self._render()
        if self._pending_open is not None:
            self._path.append(self._pending_open)
            self._sels.append(0)
            self._last_count = 0
            self._top = 0
        elif self._back:
            if not self._path:
                self.set_open(False)
            else:
                self._path.pop()
                self._sels.pop()
                self._last_count = 0
                self._top = 0

    # ---- inside
    def _pressed(self, which: int) -> int:
        a = self._act[which]
        if self._in is None or not a:
            return _NONE
        try:
            s = self._in.state(a)
        except InputError:
            return _NONE
        if s.just_pressed:
            self._next_repeat[which] = self.REPEAT_DELAY_MS
            return _FIRST
        if not s.pressed or which in (_OPEN, _SELECT, _BACK):
            return _NONE
        if s.held_ms >= self._next_repeat[which]:
            self._next_repeat[which] = s.held_ms + self.REPEAT_EVERY_MS
            return _REPEAT
        return _NONE

    def _claim(self, on: bool) -> None:
        if self._in is None:
            return
        for i in range(_UP, _ACTIONS):
            if self._act[i]:
                self._in.claim(self._act[i], on)

    def _path_starts_with(self, p: list[str]) -> bool:
        return len(p) <= len(self._path) and self._path[:len(p)] == p

    def _add(self, label: str, value: str, description: str, mark: int = _MARK_NONE) -> bool:
        """Adds a row when it belongs to the shown page. Returns whether it does."""
        if not self._open or self._building != self._path:
            return False
        self._rows.append(_Row(str(label), value, str(description), mark))
        self._count += 1
        return True

    def _is_selected(self) -> bool:
        return bool(self._sels) and self._count - 1 == self._sels[-1]

    def _render(self) -> None:
        st, d = self.style, self._draw
        x, w, y = st.x, st.width, st.y
        title = TextStyle(size=44, font=st.font, bold=True, shadow=True, align="center")
        small = TextStyle(size=24, font=st.font, bold=True)
        row = TextStyle(size=27, font=st.font)
        row_right = TextStyle(size=27, font=st.font, align="right")

        d.rect(x, y, w, self.HEADER_H, st.accent)
        d.text(self._title, x + w / 2, y + (self.HEADER_H - 54) / 2, st.text, title)
        y += self.HEADER_H

        d.rect(x, y, w, self.SUBTITLE_H, Color(0, 0, 0, 225))
        page = "MAIN" if not self._path else _upper(self._path[-1])
        d.text(page, x + self.PAD, y + 5, st.dim_text, small)
        sel = self._sels[-1]
        if self._count > 0:
            d.text(f"{sel + 1} / {self._count}", x + w - self.PAD, y + 5, st.dim_text,
                   TextStyle(size=24, font=st.font, bold=True, align="right"))
        y += self.SUBTITLE_H

        vis = max(1, int(st.visible_rows))
        if sel < self._top:
            self._top = sel
        if sel >= self._top + vis:
            self._top = sel - vis + 1
        self._top = min(max(self._top, 0), max(0, self._count - vis))
        top = self._top
        last = min(self._count, top + vis)
        d.rect(x, y, w, self.ROW_H * max(1, last - top), st.background)
        if self._count == 0:
            d.text("(empty)", x + self.PAD, y + 6, st.dim_text, row)
        for i in range(top, last):
            r = self._rows[i]
            s = i == sel
            if s:
                d.rect(x, y, w, self.ROW_H, st.highlight)
            tc = st.selected_text if s else st.text
            d.text(r.label, x + self.PAD, y + 6, tc, row)
            if r.value:
                vc = tc
                if r.mark == _MARK_ON:
                    vc = Color(30, 140, 60) if s else _d.green
                if r.mark == _MARK_OFF:
                    vc = Color(160, 40, 40) if s else Color(230, 90, 90)
                d.text(r.value, x + w - self.PAD, y + 6, vc, row_right)
            y += self.ROW_H
        if self._count > vis:   # scroll hint
            d.rect(x, y, w, 26, Color(0, 0, 0, 225))
            hint = "▲  ▼" if top > 0 and last < self._count else "▲" if top > 0 else "▼"
            d.text(hint, x + w / 2, y + 2, st.dim_text, TextStyle(size=20, font=st.font, bold=True, align="center"))
            y += 26
        if self._count > 0 and self._rows[sel].description:
            y += 6
            d.rect(x, y, w, self.FOOTER_H, Color(0, 0, 0, 200))
            d.text(self._rows[sel].description, x + self.PAD, y + 7, st.text, TextStyle(size=24, font=st.font))
