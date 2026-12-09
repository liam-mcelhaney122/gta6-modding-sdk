"""UI content overrides (G-119): edit a fwui prefab from your own dump and put it into the mods overlay.

`data/ui/ui_content` rows (the `.zmt` prefabs, screens, flows and animations fwui loads) are MetaDataStore entries
registered from the archive index, so a loose file cannot shadow them. The runtime (``[ui] content_overrides=1``,
``sdk/runtime/loader``) detours MetaDataStore::Load and serves a validated replacement for the row whose name32
matches. This module prepares those replacements offline:

    from gta6mod import ui_content as uc
    data = uc.read_prefab(dump, "hud/controls/ammo/ammo_counter")        # from your own dump
    new = uc.edit(data, lambda doc: uc.set_number(doc, "maxWidth", 300.0))
    uc.install(mods_root, "hud/controls/ammo/ammo_counter", new, original=data)
    for e in uc.check_overlay(mods_root): print(e)                       # what the runtime will accept

Layout (the mods overlay mirrors ``platform:/``): ``<mods>/data/ui/ui_content/<prefab id>.zmt``. The name32 of a
row is joaat of its prefab id (lower case, ``/`` separators): ``hud/controls/ammo/ammo_counter`` -> ``0x03c297dd``.
A row without a known name is addressed by a last path component ``0x<8 hex digits>.zmt``. The runtime applies the
same rules (``ui_content.cpp`` ``name32_of_path``, ``rbf0_validate``) and also requires the replacement's root element
to equal the original's at load time.

No game bytes are part of the SDK: :func:`read_prefab` reads your own dump through an extractor (the project
checkout's ``tools/phase3/native_extract.py``; pass ``extractor=`` to use another one).
"""
from __future__ import annotations

import os
import re
import struct
from dataclasses import dataclass
from typing import Callable

from .formats import rbf
from .joaat import joaat_raw

UI_CONTENT_DIR = ("data", "ui", "ui_content")
EXT = ".zmt"
# The runtime's bounds (sdk/runtime/loader/src/ui_content.hpp); the largest ui_content row of 1.0.2.1 is 2,372,401 bytes.
MAX_FILE_BYTES = 16 << 20
MAX_TOTAL_BYTES = 64 << 20
MAX_FILES = 512
MAX_REL_PATH = 240
MAX_ROOT_NAME = 127
# Build 1.0.2.1: where ui_content lives in the dump (findings/phase5/35_ui_system.md §1.1): data.rpf row 21, 1,168
# RBF0 rows, all MetaDataStore (#mt, type 0x0b) and none a resource.
GAME_BUILD = "1.0.2.1"
DUMP_ARCHIVE = "data.rpf"
DUMP_ROUTE = (21,)

_HEX_NAME = re.compile(r"^0x([0-9a-f]{8})$")


class UiContentError(ValueError):
    pass


# ------------------------------------------------------------------ names and paths
def name32(prefab: str) -> int:
    """name32 of a ui_content row from its prefab id / path stem (``hud/controls/ammo/ammo_counter``)."""
    return name32_of_path(prefab.strip("/\\") + EXT)


def name32_of_path(rel: str) -> int:
    """name32 for a path below ``<mods>/data/ui/ui_content/`` (the runtime's rules). Raises UiContentError."""
    if len(rel) > MAX_REL_PATH:
        raise UiContentError(f"path longer than {MAX_REL_PATH} characters")
    if len(rel) < 5 or not rel.lower().endswith(EXT):
        raise UiContentError("not a .zmt file")
    stem = rel[:-len(EXT)]
    parts = re.split(r"[/\\]", stem)
    for p in parts:
        if p in ("", ".", ".."):
            raise UiContentError("empty, '.' or '..' path component")
    for c in stem:
        if not 0x20 <= ord(c) < 0x7F:
            raise UiContentError(f"character {c!r} outside printable ASCII")
    norm = "/".join(parts).lower()
    m = _HEX_NAME.match(parts[-1].lower())
    if m:
        return int(m.group(1), 16)
    return joaat_raw(norm.encode("ascii"))


def overlay_dir(mods_root: str) -> str:
    return os.path.join(mods_root, *UI_CONTENT_DIR)


def overlay_path(mods_root: str, prefab: str) -> str:
    """Where the runtime looks for the replacement of `prefab` (a prefab id or ``0x<8 hex>``)."""
    rel = prefab.strip("/\\").replace("\\", "/") + EXT
    name32_of_path(rel)   # same refusals as the runtime
    return os.path.join(overlay_dir(mods_root), *rel.split("/"))


# ------------------------------------------------------------------ validation and editing
def root_name(data: bytes) -> str:
    """Root element name from the header (what the runtime compares with the original at load time)."""
    if data[:4] != rbf.MAGIC:
        raise UiContentError("not RBF0")
    pos = 8 if len(data) >= 8 and data[4] == rbf.TOK_VERSION and data[5] == 0xFF else 4
    if len(data) < pos + 4 or data[pos] != 0 or data[pos + 1] != rbf.T_ELEMENT:
        raise UiContentError("the first token is not the root element")
    k = struct.unpack_from("<H", data, pos + 2)[0]
    if not 0 < k <= MAX_ROOT_NAME or len(data) < pos + 4 + k:
        raise UiContentError("bad root name length")
    return data[pos + 4:pos + 4 + k].decode("ascii")


def validate(data: bytes) -> rbf.Document:
    """Parse `data` with the RBF0 rules the runtime applies; returns the document. Raises UiContentError."""
    if not 8 <= len(data) <= MAX_FILE_BYTES:
        raise UiContentError(f"size {len(data)} outside 8..{MAX_FILE_BYTES} bytes")
    try:
        doc = rbf.parse(data)
    except (rbf.RbfError, UnicodeDecodeError) as e:
        raise UiContentError(f"invalid RBF0: {e}") from None
    if root_name(data) != doc.root.name:
        raise UiContentError("root element is not the first token")
    return doc


def edit(data: bytes, fn: Callable[[rbf.Document], object]) -> bytes:
    """Parse, let `fn` change the document in place, write it with the RBF0 writer and validate the result."""
    doc = validate(data)
    fn(doc)
    out = rbf.write(doc)
    validate(out)
    if root_name(out) != root_name(data):
        raise UiContentError("the edit changed the root element")
    return out


def find_values(doc: rbf.Document, name: str) -> list[tuple[rbf.Element, rbf.Value]]:
    """Every typed value (attribute or leaf) called `name`, in document order, with its owning element."""
    hits = []
    for el in doc.root.iter():
        for v in el.attrs:
            if v.name == name:
                hits.append((el, v))
        for c in el.children:
            if isinstance(c, rbf.Value) and c.name == name:
                hits.append((el, c))
    return hits


def set_number(doc: rbf.Document, name: str, value: float | int, index: int = 0) -> float | int:
    """Set the `index`-th number called `name`, keeping its type and width; returns the old value."""
    hits = [(e, v) for e, v in find_values(doc, name) if v.type in (rbf.T_INT, rbf.T_FLOAT)]
    if index >= len(hits):
        raise UiContentError(f"{name}: {len(hits)} numeric value(s), index {index} requested")
    v = hits[index][1]
    old = v.value
    wide = len(v.raw) == 8
    if v.type == rbf.T_FLOAT:
        v.raw = struct.pack("<d" if wide else "<f", float(value))
    else:
        iv = int(value)
        v.raw = struct.pack(("<q" if iv < 0 else "<Q") if wide else ("<i" if iv < 0 else "<I"), iv)
    return old


def set_string(doc: rbf.Document, name: str, value: str, index: int = 0) -> str:
    """Set the `index`-th string called `name`; returns the old value."""
    hits = [(e, v) for e, v in find_values(doc, name) if v.type == rbf.T_STRING]
    if index >= len(hits):
        raise UiContentError(f"{name}: {len(hits)} string value(s), index {index} requested")
    v = hits[index][1]
    b = value.encode("utf-8")
    if len(b) > 0xFFFF:
        raise UiContentError("string longer than 65535 bytes")
    old = v.value
    v.raw = b
    return old


# ------------------------------------------------------------------ the mods overlay
def install(mods_root: str, prefab: str, data: bytes, original: bytes | None = None, overwrite: bool = True) -> str:
    """Validate `data` and write it to the overlay path of `prefab`; returns the path. With `original`, the root
    element must match it (the runtime refuses a mismatch at load time anyway)."""
    validate(data)
    if original is not None and root_name(original) != root_name(data):
        raise UiContentError(f"root element differs: original {root_name(original)}, replacement {root_name(data)}")
    path = overlay_path(mods_root, prefab)
    if os.path.exists(path) and not overwrite:
        raise UiContentError(f"{path} exists")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "wb") as fh:
        fh.write(data)
    os.replace(tmp, path)
    return path


@dataclass
class OverlayEntry:
    rel: str
    path: str
    name32: int | None
    ok: bool
    why: str = ""
    root: str = ""
    size: int = 0


def check_overlay(mods_root: str) -> list[OverlayEntry]:
    """What the runtime will do with ``<mods>/data/ui/ui_content``: the same walk (sorted, first name32 wins), size
    and count bounds and RBF0 rules. Non-.zmt files are listed with ok=False."""
    base = overlay_dir(mods_root)
    found = []
    for d, dirs, files in os.walk(base):
        dirs.sort()
        for f in files:
            full = os.path.join(d, f)
            found.append((os.path.relpath(full, base).replace(os.sep, "/"), full))
    found.sort()
    out, seen, total, good = [], {}, 0, 0
    for rel, full in found:
        try:
            h = name32_of_path(rel)
        except UiContentError as e:
            out.append(OverlayEntry(rel, full, None, False, str(e)))
            continue
        if good >= MAX_FILES:
            out.append(OverlayEntry(rel, full, h, False, f"more than {MAX_FILES} files"))
            continue
        if h in seen:
            out.append(OverlayEntry(rel, full, h, False, f"name32 0x{h:08x} already taken by {seen[h]}"))
            continue
        size = os.path.getsize(full)
        try:
            if not 8 <= size <= MAX_FILE_BYTES:
                raise UiContentError(f"size {size} outside 8..{MAX_FILE_BYTES} bytes")
            with open(full, "rb") as fh:
                data = fh.read()
            doc = validate(data)
        except UiContentError as e:
            out.append(OverlayEntry(rel, full, h, False, str(e), size=size))
            continue
        if total + size > MAX_TOTAL_BYTES:
            out.append(OverlayEntry(rel, full, h, False, f"more than {MAX_TOTAL_BYTES} bytes in all", size=size))
            continue
        seen[h] = rel
        total += size
        good += 1
        out.append(OverlayEntry(rel, full, h, True, "", doc.root.name, size))
    return out


# ------------------------------------------------------------------ reading your own dump
class RepoExtractor:
    """Reads rows through the project checkout's RPF9 extractor (tools/phase3/native_extract.py, rpf9go). It is
    not part of the published SDK; without it, pass any object with ``rows(archive, route) -> [{'row', 'name32'}]``
    and ``extract(archive, route, row) -> bytes``."""

    def __init__(self, repo_root: str | None = None):
        from .paths import repo_root as _repo
        root = repo_root or _repo()
        self.tools = os.path.join(root, "tools", "phase3")
        if not os.path.isfile(os.path.join(self.tools, "native_extract.py")):
            raise UiContentError("no RPF9 extractor: tools/phase3/native_extract.py is not in this checkout "
                                 "(pass extractor=... or extract the row yourself)")

        self._open = {}

    def _get(self, archive: str, route: tuple):
        key = (os.path.abspath(archive), tuple(route))
        if key not in self._open:
            import sys
            if self.tools not in sys.path:
                sys.path.insert(0, self.tools)
            import native_extract  # noqa: E402  (project tool)
            self._open[key] = native_extract.NativeExtractor(archive, route, allow_fallback=False)
        return self._open[key]

    def rows(self, archive: str, route: tuple) -> list[dict]:
        return self._get(archive, route)._ls()["entries"]

    def extract(self, archive: str, route: tuple, row: int) -> bytes:
        ex = self._get(archive, route)
        data, _meta = ex.extract(ex.mount_pack(), row)
        return data

    def close(self) -> None:
        for ex in self._open.values():
            ex.close()
        self._open.clear()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


def read_prefab(dump: str, prefab: str, extractor=None) -> bytes:
    """The ui_content row of `prefab` (id or ``0x<8 hex>``) from your own dump, validated as RBF0."""
    archive = os.path.join(dump, DUMP_ARCHIVE)
    if not os.path.isfile(archive):
        raise UiContentError(f"{archive} not found")
    own = extractor is None
    ex = extractor or RepoExtractor()
    try:
        h = name32(prefab)
        rows = [r for r in ex.rows(archive, DUMP_ROUTE) if r.get("name32") == f"{h:08x}"]
        if len(rows) != 1:
            raise UiContentError(f"{prefab}: {len(rows)} rows with name32 0x{h:08x} in {DUMP_ARCHIVE}/{DUMP_ROUTE[0]}")
        data = ex.extract(archive, DUMP_ROUTE, rows[0]["row"])
    finally:
        if own:
            ex.close()
    validate(data)
    return data
