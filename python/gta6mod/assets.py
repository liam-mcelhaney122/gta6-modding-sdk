"""Mod asset packages (sdk/docs/assets.md): names, the texture dictionary format the runtime reads, package checks.

A package's ``assets`` component is a folder::

    assets/
      assets.json                 build manifest (rsc8go txdbuild reads it)
      src/...                     the mod's own PNG/DDS images
      replace/txd/<name>.#td      built: textures replacing same-named textures of game dictionary <name>
      add/txd/<name>.#td          built: a new dictionary registered as <name>
      replace/script/<name>.#script   built: a program served instead of the game program <name> (G-141)
      add/script/<name>.#script       built: a new program registered as <name>

``<name>`` is the dictionary's stem (lower case) or ``0x`` + 16 hex digits (its name64) for an unnamed game
dictionary. The runtime (``[assets]`` in gta6mod_runtime.ini) keys replacements by ``name64(stem)``, the same value as
the archive's name64 column and the TxdStore map key (findings/phase3/27_custom_assets.md). Programs are keyed by
``name32(stem)`` (joaat over the same LUT), the ScriptStore map key (findings/phase4/13_script_store.md).
"""
from __future__ import annotations

import json
import os
import re
import struct
from dataclasses import dataclass, field

M64 = (1 << 64) - 1
RSC8_MAGIC = 0x38435352
VIRTUAL_BASE = 0x50000000
PHYSICAL_BASE = 0x60000000
MAX_FILE_BYTES = 256 << 20

_STEM = re.compile(r"^[a-z0-9_][a-z0-9_.-]{0,95}$")
_HEX = re.compile(r"^0x[0-9a-fA-F]{16}$")


def _norm(b: bytes) -> bytes:
    """The stem LUT 0x1465b23b0 on ASCII: A-Z -> a-z, '\\' -> '/'."""
    return bytes((c | 0x20) if 0x41 <= c <= 0x5A else (0x2F if c == 0x5C else c) for c in b)


def _rotl(x: int, r: int) -> int:
    return ((x << r) | (x >> (64 - r))) & M64


def _fmix(k: int) -> int:
    k ^= k >> 33
    k = (k * 0xFF51AFD7ED558CCD) & M64
    k ^= k >> 33
    k = (k * 0xC4CEB9FE1A85EC53) & M64
    return k ^ (k >> 33)


def name64(name: str | bytes) -> int:
    """MurmurHash3_x64_128 h1 (seed 0) of the normalised bytes: the archive name64 / TxdStore key of a stem."""
    data = _norm(name.encode("ascii") if isinstance(name, str) else name)
    c1, c2 = 0x87C37B91114253D5, 0x4CF5AD432745937F
    h1 = h2 = 0
    n = len(data)
    nb = n // 16
    for i in range(nb):
        k1 = int.from_bytes(data[16 * i:16 * i + 8], "little")
        k2 = int.from_bytes(data[16 * i + 8:16 * i + 16], "little")
        k1 = (_rotl((k1 * c1) & M64, 31) * c2) & M64
        h1 ^= k1
        h1 = (((_rotl(h1, 27) + h2) & M64) * 5 + 0x52DCE729) & M64
        k2 = (_rotl((k2 * c2) & M64, 33) * c1) & M64
        h2 ^= k2
        h2 = (((_rotl(h2, 31) + h1) & M64) * 5 + 0x38495AB5) & M64
    tail = data[16 * nb:]
    k1 = k2 = 0
    for i in range(len(tail) - 1, 7, -1):
        k2 ^= tail[i] << (8 * (i - 8))
    if len(tail) > 8:
        k2 = (_rotl((k2 * c2) & M64, 33) * c1) & M64
        h2 ^= k2
    for i in range(min(len(tail), 8) - 1, -1, -1):
        k1 ^= tail[i] << (8 * i)
    if tail:
        k1 = (_rotl((k1 * c1) & M64, 31) * c2) & M64
        h1 ^= k1
    h1 ^= n
    h2 ^= n
    h1 = (h1 + h2) & M64
    h2 = (h2 + h1) & M64
    return (_fmix(h1) + _fmix(h2)) & M64


def joaat_lower(s: str) -> int:
    """Texture dictionary codes: one-at-a-time hash of the lower-cased name."""
    h = 0
    for c in s.lower().encode("ascii"):
        h = (h + c) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    return (h + (h << 15)) & 0xFFFFFFFF


def dictionary_key(name: str) -> int:
    """name64 of a dictionary name as a package names it (stem or 0x form); ValueError otherwise."""
    if _HEX.match(name):
        return int(name[2:], 16)
    if name.startswith("0x") or not _STEM.match(name):
        raise ValueError(f"dictionary name {name!r}: lower-case letters, digits, '_', '.', '-' (up to 96), "
                         "or 0x + 16 hex digits")
    return name64(name)


@dataclass
class Texture:
    name: str
    code: int
    width: int
    height: int
    depth: int
    dimension: int
    format: int
    swizzle: int
    mips: int
    size: int


@dataclass
class Dictionary:
    virtual_size: int
    physical_size: int
    textures: list[Texture] = field(default_factory=list)


def parse_txd(b: bytes) -> Dictionary:
    """The checks the runtime's parse_txd makes (sdk/runtime/loader/src/assets.cpp): RSC8 0x03 stored, lengths,
    codes strictly ascending and equal to joaat of the names, surfaces inside the physical segment."""
    if len(b) < 16 or struct.unpack_from("<I", b)[0] != RSC8_MAGIC:
        raise ValueError("not an RSC8 file")
    if b[4] != 0x03 or b[5] != 0x1F:
        raise ValueError(f"RSC8 version bytes {b[4]:02x} {b[5]:02x}, want 03 1f (texture dictionary, stored)")
    vf, pf = struct.unpack_from("<II", b, 8)
    vs, ps = vf & 0x7FFFFFF0, pf & 0xFFFFFFF0
    if 16 + vs + ps != len(b):
        raise ValueError(f"length {len(b)} != 16 + virtual {vs} + physical {ps}")
    v = memoryview(b)[16:16 + vs]

    def vspan(ptr: int, n: int) -> memoryview:
        off = ptr - VIRTUAL_BASE
        if off < 0 or off > vs or n > vs - off:
            raise ValueError(f"pointer {ptr:#x}+{n:#x} outside the virtual segment")
        return v[off:off + n]

    root = vspan(VIRTUAL_BASE, 0x40)
    if struct.unpack_from("<Q", root)[0] != 0:
        raise ValueError("dictionary root holds a vtable")
    codes_p, nc = struct.unpack_from("<QH", root, 0x20)
    ents_p, ne = struct.unpack_from("<QH", root, 0x30)
    if nc != ne or ne == 0:
        raise ValueError(f"{nc} codes, {ne} entries")
    codes = struct.unpack_from(f"<{nc}I", vspan(codes_p, 4 * nc))
    ents = struct.unpack_from(f"<{ne}Q", vspan(ents_p, 8 * ne))
    d = Dictionary(vs, ps)
    for i, (code, ep) in enumerate(zip(codes, ents)):
        if i and code <= codes[i - 1]:
            raise ValueError(f"codes not strictly ascending at {i}")
        t = vspan(ep, 0x50)
        units, unit = struct.unpack_from("<IH", t, 8)
        data = struct.unpack_from("<Q", t, 0x18)[0]
        name_p = struct.unpack_from("<Q", t, 0x30)[0]
        w, h, dep = struct.unpack_from("<HHH", t, 0x38)
        size = units * (unit & 0xFFF)
        if data < PHYSICAL_BASE or data - PHYSICAL_BASE + size > ps:
            raise ValueError(f"entry {i}: surface outside the physical segment")
        node = vspan(name_p, 9)
        if struct.unpack_from("<Q", node)[0] & 7:
            raise ValueError(f"entry {i}: name node kind is not 0")
        off = name_p - VIRTUAL_BASE + 8
        end = bytes(v[off:off + 128]).find(b"\0")
        if end <= 0:
            raise ValueError(f"entry {i}: name empty or longer than 127")
        name = bytes(v[off:off + end]).decode("ascii")
        if joaat_lower(name) != code:
            raise ValueError(f"entry {i} {name!r}: code {code:#010x} is not joaat of the name")
        d.textures.append(Texture(name, code, w, h, dep, t[0x3E], t[0x3F], t[0x40], t[0x42], size))
    return d


# ---------------------------------------------------------------------------------------------------------------------
# Script programs (G-141, findings/phase4/13_script_store.md): <folder>/replace/script/<name>.#script and
# <folder>/add/script/<name>.#script, built by `g6script` (tools/decomp-rs) from the manifest's "scripts" part.

SCRIPT_EXT = ".#script"
NATIVE_KEY_DELTA = 0x01D109B0
MAX_LINKS = 64
_SCRIPT_STEM = re.compile(r"^[a-z0-9_-]{1,96}$")
_HEX32 = re.compile(r"^0x[0-9a-fA-F]{8}$")
_PLACEHOLDER = re.compile(r"\{([A-Z0-9_]+)\}")
# header qwords the placement relocates (scrProgram placement 0x143e091c0) and the record fields (0x14558ea70)
_PROG_PTRS = (0x08, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0x98, 0xA0, 0xA8, 0xB0, 0xE8, 0xF0, 0x100, 0x108, 0x148, 0x170)
_RECORD_PTRS = (0x28, 0x38, 0x40, 0x48, 0x50, 0x58, 0x60)


def name32(name: str | bytes) -> int:
    """joaat over the stem LUT (A-Z -> a-z, '\\' -> '/'): the archive's name32 and the ScriptStore key."""
    h = 0
    for c in _norm(name.encode("ascii") if isinstance(name, str) else name):
        h = (h + c) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    return (h + (h << 15)) & 0xFFFFFFFF


def script_key(name: str, new: bool = False) -> int:
    """name32 of a program name as a package names it (stem, or 0x + 8 hex digits for replace); ValueError otherwise."""
    if _HEX32.match(name):
        if new:
            raise ValueError(f"new program {name!r} needs a real name, not a 0x name32")
        return int(name[2:], 16)
    if name.startswith("0x") or not _SCRIPT_STEM.match(name):
        raise ValueError(f"program name {name!r}: lower-case letters, digits, '_', '-' (1..96, no '.'), or 0x + 8 hex digits")
    return name32(name)


def _page_split(size: int) -> list[int]:
    return [size] if size <= 0x10000 or size % 0x10000 == 0 else [size // 0x10000 * 0x10000, size % 0x10000]


@dataclass
class Program:
    hash: int
    size: int
    pages: list[int]
    links: list[int]
    entries: list[tuple[int, int, int]]


def parse_script(b: bytes) -> Program:
    """The checks the runtime's parse_script makes (sdk/runtime/loader/src/assets.cpp) and g6script's check: RSC8
    0x31 stored, flags size|3 and 0|1, format 0x6f, the native-key relation, relocated pointers inside, chunks of known
    length inside one page, page-map count, 1..64 link records, entries inside the code."""
    if len(b) < 16 + 0x180 or struct.unpack_from("<I", b)[0] != RSC8_MAGIC:
        raise ValueError("not an RSC8 file")
    if b[4] != 0x31 or b[5] != 0x1F:
        raise ValueError(f"RSC8 version bytes {b[4]:02x} {b[5]:02x}, want 31 1f (script program, stored)")
    vf, pf = struct.unpack_from("<II", b, 8)
    if vf & 0xF != 3 or pf != 1:
        raise ValueError(f"flags {vf:#010x} {pf:#010x}, want virtual size|3 and physical 0|1")
    vs = vf & 0x7FFFFFF0
    if 16 + vs != len(b):
        raise ValueError(f"length {len(b)} != 16 + virtual {vs}")
    s = memoryview(b)[16:]
    u16 = lambda o: struct.unpack_from("<H", s, o)[0]  # noqa: E731
    u32 = lambda o: struct.unpack_from("<I", s, o)[0]  # noqa: E731
    u64 = lambda o: struct.unpack_from("<Q", s, o)[0]  # noqa: E731
    if u16(0x18) != 0x6F:
        raise ValueError(f"header format {u16(0x18):#x}, want 0x6f")
    h = u32(0x10)
    key = u32(0x24)
    if (((key >> 12) | (key << 20)) & 0xFFFFFFFF) ^ h != NATIVE_KEY_DELTA:
        raise ValueError("+0x24 does not satisfy ror32(+0x24,12) ^ hash = 0x01d109b0 (the native base would be wrong)")
    pages = _page_split(vs)

    def inside(ptr: int, n: int = 1) -> bool:
        return ptr >= VIRTUAL_BASE and ptr - VIRTUAL_BASE < vs and n <= vs - (ptr - VIRTUAL_BASE)

    def one_page(ptr: int, n: int) -> bool:
        a = ptr - VIRTUAL_BASE
        return n == 0 or (a < pages[0]) == (a + n - 1 < pages[0])

    for o in _PROG_PTRS:
        if u64(o) and not inside(u64(o)):
            raise ValueError(f"header +{o:#x} = {u64(o):#x} outside the segment")
    if u64(0x108):
        raise ValueError("+0x108 is set (format not modelled)")
    nrec, n40, nnat, nent, nl = u32(0x28), u32(0x38), u32(0xB8), u32(0xC8), u32(0x144)
    if nrec > 0x10000 or n40 > 0x100000 or nnat > 0x10000 or nent > 0x10000:
        raise ValueError("implausible counts")
    if not 1 <= nl <= MAX_LINKS:
        raise ValueError(f"{nl} link records (1..{MAX_LINKS})")
    spans = ((0x08, 0x10 + 8 * len(pages), "page map", True), (0xE8, u32(0xF8), "code", True), (0xF0, u32(0xFC), "data", False),
             (0x100, 12 * nent, "entries", True), (0x148, 0x18 * nl, "links", True), (0x30, 0x88 * nrec, "records", True),
             (0x40, 16 * n40, "+0x40 array", True), (0xB0, 4 * nnat, "+0xb0 table", False), (0xA8, 8 * nnat, "+0xa8 table", False))
    for o, n, what, need in spans:
        v = u64(o)
        if not v:
            if n and need:
                raise ValueError(f"{what}: {n} bytes declared, no pointer")
            continue
        if not inside(v, n) or not one_page(v, n):
            raise ValueError(f"{what} outside the segment or across the page boundary")
    if s[u64(0x08) - VIRTUAL_BASE + 8] != len(pages):
        raise ValueError(f"page map count is not {len(pages)} (the page split of {vs} bytes)")
    rec = u64(0x30) - VIRTUAL_BASE
    for i in range(nrec):
        for f in _RECORD_PTRS:
            v = u64(rec + 0x88 * i + f)
            if v and not inside(v):
                raise ValueError(f"record {i} +{f:#x} outside the segment")
    a40 = u64(0x40) - VIRTUAL_BASE
    for i in range(n40):
        if u64(a40 + 16 * i) and not inside(u64(a40 + 16 * i)):
            raise ValueError(f"+0x40 element {i} outside the segment")
    lo = u64(0x148) - VIRTUAL_BASE
    links = [u32(lo + 0x18 * i + 8) for i in range(1, nl)]
    eo = u64(0x100) - VIRTUAL_BASE
    entries = [(u32(eo + 12 * i), u32(eo + 12 * i + 4), u32(eo + 12 * i + 8)) for i in range(nent)]
    for i, e in enumerate(entries):
        if e[1] >= u32(0xF8):
            raise ValueError(f"entry {i} code offset {e[1]:#x} outside the code")
    return Program(h, vs, pages, links, entries)


def check_script_entry(e: object) -> str | None:
    """A problem with one entry of the manifest's "scripts" part, or None."""
    if not isinstance(e, dict):
        return "an entry is not an object"
    mode, name = e.get("mode"), e.get("name", "")
    if mode not in ("add", "replace"):
        return f"program {name!r}: mode must be add or replace"
    try:
        script_key(name, new=(mode == "add"))
    except ValueError as x:
        return str(x)
    allowed = {"name", "mode", "listing", "entry_args", "entry_hash", "template"} if mode == "add" else {"name", "mode", "payload", "original"}
    extra = set(e) - allowed
    if extra:
        return f"program {name!r} ({mode}): unknown field(s) {sorted(extra)}"
    if mode == "add":
        if not isinstance(e.get("listing"), str):
            return f"program {name!r}: add needs \"listing\" (a g6script listing, path inside the assets folder)"
        if not isinstance(e.get("entry_args", 0), int) or not 0 <= e.get("entry_args", 0) <= 15:
            return f"program {name!r}: entry_args must be 0..15"
        eh = e.get("entry_hash", "0x0")
        if not (isinstance(eh, str) and re.match(r"^0x[0-9a-fA-F]{1,8}$", eh)):
            return f"program {name!r}: entry_hash must be a 0x hex string"
    else:
        has_payload, original = isinstance(e.get("payload"), str), e.get("original") is True
        if has_payload == original:
            return f"program {name!r}: replace needs exactly one of \"payload\" (a modified program payload) or \"original\": true"
    return None


def native_rvas(index_path: str) -> dict[str, int]:
    """Native name -> handler RVA, for natives the index marks observed with a handler (sdk/data/generated)."""
    with open(index_path, encoding="utf-8") as fh:
        d = json.load(fh)
    out = {}
    for n in d.get("natives", []):
        if n.get("name") and n.get("status") == "observed" and isinstance(n.get("handler_rva"), int):
            out[n["name"]] = n["handler_rva"]
    return out


def preprocess_listing(text: str, natives: dict[str, int]) -> str:
    """Replace {NATIVE_NAME} by the native's handler RVA (the operand NATIVE takes). Unknown or unobserved: ValueError."""
    def sub(m: re.Match) -> str:
        if m.group(1) not in natives:
            raise ValueError(f"native {m.group(1)} has no observed handler in the natives index")
        return f"{natives[m.group(1)]:#x}"
    return _PLACEHOLDER.sub(sub, text)


def build_scripts(folder: str, g6script: str, dump: str | None = None, repo: str | None = None,
                  natives_index: str | None = None, run=None) -> list[str]:
    """Build the manifest's "scripts" part of one assets folder with g6script (tools/decomp-rs):
    add      -> g6script new <listing, {NATIVE} replaced> --name <name> [--template T] --out add/script/<name>.#script
    replace  -> g6script fit <payload> --out replace/script/<name>.#script     (into the dump original's pages)
                g6script fit --hash <name32> --out ...                           ("original": true, live check 1)
    Returns the files written. `run` replaces subprocess.run (tests)."""
    import subprocess
    import tempfile
    run = run or subprocess.run
    with open(os.path.join(folder, "assets.json"), encoding="utf-8") as fh:
        m = json.load(fh)
    entries = m.get("scripts", []) if isinstance(m, dict) else []
    for e in entries:
        p = check_script_entry(e)
        if p:
            raise ValueError(f"assets.json: {p}")
    common = (["--dump", dump] if dump else []) + (["--repo-root", repo] if repo else [])
    natives = native_rvas(natives_index) if natives_index else {}
    written = []
    root = os.path.realpath(folder)

    def inside(rel: str) -> str:
        p = os.path.realpath(os.path.join(folder, rel))
        if os.path.commonpath([root, p]) != root:
            raise ValueError(f"{rel!r} leaves the assets folder")
        return p

    with tempfile.TemporaryDirectory(prefix="g6script_build_") as tmp:
        for e in entries:
            name, mode = e["name"], e["mode"]
            out = os.path.join(folder, mode, "script", name + SCRIPT_EXT)
            os.makedirs(os.path.dirname(out), exist_ok=True)
            if mode == "add":
                with open(inside(e["listing"]), encoding="utf-8") as fh:
                    text = preprocess_listing(fh.read(), natives)
                lst = os.path.join(tmp, name + ".g6s")
                with open(lst, "w", encoding="utf-8", newline="\n") as fh:
                    fh.write(text)
                cmd = [g6script, "new", lst, "--name", name, "--entry-args", str(e.get("entry_args", 0)),
                       "--entry-hash", e.get("entry_hash", "0x0")]
                if e.get("template"):
                    cmd += ["--template", e["template"]]
            elif e.get("original"):
                cmd = [g6script, "fit", "--hash", f"{script_key(name):#010x}"]
            else:
                cmd = [g6script, "fit", os.path.join(folder, e["payload"])]
            r = run(cmd + common + ["--out", out], capture_output=True, text=True)
            if r.returncode != 0:
                raise ValueError(f"g6script failed for {name!r}: {(r.stderr or r.stdout).strip()}")
            written.append(out)
    return written


def check_assets_folder(folder: str) -> list[str]:
    """Problems of one assets folder (empty list: fine): the manifest's form, the built files' names and format,
    manifest entries without a built file."""
    problems: list[str] = []
    man = os.path.join(folder, "assets.json")
    listed: dict[tuple[str, str], list[str]] = {}
    scripts_listed: set[tuple[str, str]] = set()
    if os.path.isfile(man):
        try:
            with open(man, encoding="utf-8") as fh:
                m = json.load(fh)
        except (OSError, ValueError) as e:
            return [f"assets.json: {e}"]
        if not isinstance(m, dict) or m.get("format") != 1 or set(m) - {"format", "txd", "scripts"}:
            problems.append("assets.json: needs {\"format\": 1, \"txd\": [...], \"scripts\": [...]} and nothing else")
        for e in m.get("scripts", []) if isinstance(m, dict) else []:
            p = check_script_entry(e)
            if p:
                problems.append(f"assets.json: {p}")
            else:
                scripts_listed.add((e["mode"], e["name"]))
        for d in m.get("txd", []) if isinstance(m, dict) else []:
            try:
                dictionary_key(d.get("name", ""))
            except ValueError as e:
                problems.append(f"assets.json: {e}")
                continue
            if d.get("mode") not in ("add", "replace"):
                problems.append(f"assets.json: dictionary {d.get('name')!r}: mode must be add or replace")
                continue
            if d["mode"] == "add" and d["name"].startswith("0x"):
                problems.append(f"assets.json: new dictionary {d['name']!r} needs a real name")
            listed[(d["mode"], d["name"])] = [t.get("name", "") for t in d.get("textures", [])]
    for mode in ("replace", "add"):
        sub = os.path.join(folder, mode, "txd")
        if not os.path.isdir(sub):
            continue
        for fn in sorted(os.listdir(sub)):
            p = os.path.join(sub, fn)
            if not fn.lower().endswith(".#td"):
                problems.append(f"{mode}/txd/{fn}: not a .#td file")
                continue
            stem = fn[:-4]
            try:
                dictionary_key(stem)
            except ValueError as e:
                problems.append(f"{mode}/txd/{fn}: {e}")
                continue
            if os.path.getsize(p) > MAX_FILE_BYTES:
                problems.append(f"{mode}/txd/{fn}: larger than {MAX_FILE_BYTES} bytes")
                continue
            try:
                with open(p, "rb") as fh:
                    d = parse_txd(fh.read())
            except (OSError, ValueError, UnicodeDecodeError) as e:
                problems.append(f"{mode}/txd/{fn}: {e}")
                continue
            want = listed.pop((mode, stem), None)
            if want is not None:
                have = {t.name.lower() for t in d.textures}
                for t in want:
                    if t.lower() not in have:
                        problems.append(f"{mode}/txd/{fn}: texture {t!r} of assets.json is not in the built file (rebuild)")
    for (mode, name) in listed:
        problems.append(f"assets.json lists {mode} dictionary {name!r} but {mode}/txd/{name}.#td is not built "
                        "(rsc8go txdbuild --manifest assets.json)")
    for mode in ("replace", "add"):
        sub = os.path.join(folder, mode, "script")
        if not os.path.isdir(sub):
            continue
        for fn in sorted(os.listdir(sub)):
            p = os.path.join(sub, fn)
            if not fn.lower().endswith(SCRIPT_EXT):
                problems.append(f"{mode}/script/{fn}: not a {SCRIPT_EXT} file")
                continue
            stem = fn[:-len(SCRIPT_EXT)]
            try:
                key = script_key(stem, new=(mode == "add"))
            except ValueError as e:
                problems.append(f"{mode}/script/{fn}: {e}")
                continue
            if os.path.getsize(p) > MAX_FILE_BYTES:
                problems.append(f"{mode}/script/{fn}: larger than {MAX_FILE_BYTES} bytes")
                continue
            try:
                with open(p, "rb") as fh:
                    prog = parse_script(fh.read())
            except (OSError, ValueError) as e:
                problems.append(f"{mode}/script/{fn}: {e}")
                continue
            if prog.hash != key:
                problems.append(f"{mode}/script/{fn}: the header names program {prog.hash:#010x}, the file name {key:#010x}")
            if mode == "add" and prog.links:
                problems.append(f"{mode}/script/{fn}: a new program must not link other programs (no dependency list)")
            scripts_listed.discard((mode, stem))
    for (mode, name) in sorted(scripts_listed):
        problems.append(f"assets.json lists {mode} program {name!r} but {mode}/script/{name}{SCRIPT_EXT} is not built "
                        "(python -m gta6mod assets scripts <package> --dump <dump>)")
    return problems


def package_asset_folders(package: str) -> list[str]:
    """The folders of a package's components of type "assets" (mod.json), inside the package."""
    with open(os.path.join(package, "mod.json"), encoding="utf-8") as fh:
        mod = json.load(fh)
    out = []
    root = os.path.realpath(package)
    for c in mod.get("components", []):
        if isinstance(c, dict) and c.get("type") == "assets":
            p = os.path.realpath(os.path.join(package, c.get("path", "")))
            if os.path.commonpath([root, p]) != root or p == root:
                raise ValueError(f"assets path {c.get('path')!r} leaves the package")
            out.append(p)
    return out
