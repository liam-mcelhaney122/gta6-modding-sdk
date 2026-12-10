"""gta6mod.assets (sdk/docs/assets.md): name64, the texture dictionary checks the runtime makes, package checks.

Offline: name64 vectors (the archive's name64 column, findings/phase3/12; rpf9go/names), a dictionary laid out the way
txdbuild writes it, refusals, folder checks. With Go on PATH: the example package's add dictionary is built by
``rsc8go txdbuild`` into a temporary folder and passes the Python checks. With G6_DUMP as well: the replace dictionary
(the loading-screen spinner) is built against the dump and checked.
"""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SDK = os.path.abspath(os.path.join(HERE, "..", ".."))
REPO = os.path.dirname(SDK)
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import assets as am  # noqa: E402

DUMP = os.environ.get("G6_DUMP")
GO = shutil.which("go")
EXAMPLE = os.path.join(SDK, "examples", "custom_assets")


def build_txd(textures):
    """[(name, w, h, fmt, mips, size, fill)] -> bytes, the writer's layout (tools/phase3/rsc8go/txd/writer.go)."""
    t = sorted(textures, key=lambda x: am.joaat_lower(x[0]))
    n = len(t)
    tex_at = 0x70
    ents = (tex_at + n * 0x70 + 15) & ~15
    codes = (ents + 8 * n + 15) & ~15
    names, end = [], codes + 4 * n
    for x in t:
        end = (end + 7) & ~7
        names.append(end)
        end += 8 + len(x[0]) + 1
    vs = (end + 15) & ~15
    dat, pe = [], 0
    for x in t:
        pe = (pe + 4095) & ~4095
        dat.append(pe)
        pe += x[5]
    ps = (pe + 4095) & ~4095
    v, p = bytearray(vs), bytearray(ps)
    VB, PB = am.VIRTUAL_BASE, am.PHYSICAL_BASE
    struct.pack_into("<Q", v, 8, VB + 0x40)
    struct.pack_into("<I", v, 0x18, 1)
    struct.pack_into("<QHH", v, 0x20, VB + codes, n, n)
    struct.pack_into("<QHH", v, 0x30, VB + ents, n, n)
    v[0x48], v[0x49] = 1, 1
    for i, (name, w, h, fmt, mips, size, fill) in enumerate(t):
        o = tex_at + i * 0x70
        struct.pack_into("<IHHH", v, o + 8, size // 16, 16, 8, 0x980)
        struct.pack_into("<Q", v, o + 0x18, PB + dat[i])
        struct.pack_into("<Q", v, o + 0x28, VB + o + 0x50)
        struct.pack_into("<Q", v, o + 0x30, VB + names[i])
        struct.pack_into("<HHHBBBBB", v, o + 0x38, w, h, 1, 1, fmt, 5, 0, mips)
        struct.pack_into("<Q", v, ents + 8 * i, VB + o)
        struct.pack_into("<I", v, codes + 4 * i, am.joaat_lower(name))
        v[names[i] + 8:names[i] + 8 + len(name)] = name.encode()
        p[dat[i]:dat[i] + size] = bytes([fill]) * size
    return struct.pack("<IIII", am.RSC8_MAGIC, 0x1F03, vs, ps | 3) + bytes(v) + bytes(p)


class Names(unittest.TestCase):
    def test_name64_vectors(self):
        for s, h in [("story000", 0x047E6E6147FA3186), ("g6_example_icons", 0x683E313B949B2A4C),
                     ("A\\B/CDEFGHIJKLMNOPQRSTUV.x", 0xD73CE9617D441A68), ("", 0), ("abcdefgh", 0xCC8A0AB037EF8C02)]:
            self.assertEqual(am.name64(s), h, s)

    def test_dictionary_key(self):
        self.assertEqual(am.dictionary_key("0x047E6E6147FA3186"), 0x047E6E6147FA3186)
        self.assertEqual(am.dictionary_key("loading_screen_spinner"), am.name64("loading_screen_spinner"))
        for bad in ("Upper", "0x12345", "a b", "", "x" * 97):
            with self.assertRaises(ValueError, msg=bad):
                am.dictionary_key(bad)

    def test_joaat(self):
        self.assertEqual(am.joaat_lower("A"), am.joaat_lower("a"))


class Parse(unittest.TestCase):
    def test_round(self):
        b = build_txd([("G6_Badge", 64, 64, 98, 1, 4096, 0xAB), ("g6_flat", 4, 4, 28, 1, 4096, 0xCD)])
        d = am.parse_txd(b)
        self.assertEqual(sorted(t.name for t in d.textures), ["G6_Badge", "g6_flat"])
        self.assertTrue(all(t.size == 4096 and t.swizzle == 5 for t in d.textures))

    def test_refusals(self):
        b = bytearray(build_txd([("a", 4, 4, 28, 1, 4096, 1), ("b", 4, 4, 28, 1, 4096, 2)]))
        cases = {
            "magic": lambda x: x.__setitem__(0, 0),
            "version": lambda x: x.__setitem__(4, 0x41),
            "length": lambda x: x.pop(),
            "surface": lambda x: struct.pack_into("<Q", x, 16 + 0x70 + 0x18, am.PHYSICAL_BASE + 0x100000),
        }
        for what, mut in cases.items():
            c = bytearray(b)
            mut(c)
            with self.assertRaises(ValueError, msg=what):
                am.parse_txd(bytes(c))


class Folder(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="g6_assets_")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def write(self, rel, data):
        p = os.path.join(self.tmp, *rel.split("/"))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as fh:
            fh.write(data)

    def test_good_and_bad(self):
        self.write("assets.json", json.dumps({"format": 1, "txd": [
            {"name": "g6_x", "mode": "add", "textures": [{"name": "t1", "image": "src/a.png", "format": "BC7_UNORM"}]},
            {"name": "g6_missing", "mode": "add", "textures": [{"name": "t", "image": "src/a.png", "format": "BC7_UNORM"}]}]}).encode())
        self.write("add/txd/g6_x.#td", build_txd([("t1", 4, 4, 28, 1, 4096, 1)]))
        self.write("replace/txd/Bad Name.#td", build_txd([("t1", 4, 4, 28, 1, 4096, 1)]))
        self.write("replace/txd/0x0000000000000001.#td", b"RSC8 broken")
        problems = am.check_assets_folder(self.tmp)
        self.assertTrue(any("Bad Name" in p for p in problems), problems)
        self.assertTrue(any("0x0000000000000001" in p for p in problems), problems)
        self.assertTrue(any("g6_missing" in p and "not built" in p for p in problems), problems)
        self.assertFalse(any("g6_x.#td" in p for p in problems), problems)

    def test_package_component_paths(self):
        self.write("mod.json", json.dumps({"format": 1, "components": [{"type": "assets", "path": "../outside"}]}).encode())
        with self.assertRaises(ValueError):
            am.package_asset_folders(self.tmp)
        self.write("mod.json", json.dumps({"format": 1, "components": [{"type": "assets", "path": "assets"}]}).encode())
        self.assertEqual(am.package_asset_folders(self.tmp), [os.path.realpath(os.path.join(self.tmp, "assets"))])


@unittest.skipUnless(GO and os.path.isdir(os.path.join(REPO, "tools", "phase3", "rsc8go")),
                     "needs Go on PATH and tools/phase3/rsc8go (private; not in the public repository)")
class ExampleBuild(unittest.TestCase):
    """The example package's manifest through the real builder, into a temporary copy."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="g6_assets_ex_")
        cls.exe = os.path.join(cls.tmp, "rsc8go.exe")
        subprocess.run([GO, "build", "-o", cls.exe, "./cmd/rsc8go"], cwd=os.path.join(REPO, "tools", "phase3", "rsc8go"),
                       check=True, capture_output=True)
        cls.pkg = os.path.join(cls.tmp, "custom_assets")
        shutil.copytree(EXAMPLE, cls.pkg, ignore=shutil.ignore_patterns("build", "replace", "add"))
        subprocess.run([sys.executable, os.path.join(cls.pkg, "assets", "src", "make_images.py")], check=True, capture_output=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def manifest(self, modes):
        with open(os.path.join(self.pkg, "assets", "assets.json"), encoding="utf-8") as fh:
            m = json.load(fh)
        m["txd"] = [d for d in m["txd"] if d["mode"] in modes]
        p = os.path.join(self.pkg, "assets", f"assets_{'_'.join(modes)}.json")
        with open(p, "w", encoding="utf-8") as fh:
            json.dump(m, fh)
        return p

    def test_add(self):
        r = subprocess.run([self.exe, "txdbuild", "--manifest", self.manifest(["add"])], capture_output=True, text=True,
                           env={**os.environ, "G6_DUMP": ""})
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(os.path.join(self.pkg, "assets", "add", "txd", "g6_example_icons.#td"), "rb") as fh:
            d = am.parse_txd(fh.read())
        t = d.textures[0]
        self.assertEqual((t.name, t.width, t.height, t.format, t.mips), ("g6_example_badge", 64, 64, 98, 7))

    def test_replace_needs_dump(self):
        r = subprocess.run([self.exe, "txdbuild", "--manifest", self.manifest(["replace"])], capture_output=True, text=True,
                           env={**os.environ, "G6_DUMP": ""})
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("dump", r.stderr)

    @unittest.skipUnless(DUMP, "G6_DUMP not set")
    def test_replace_against_dump(self):
        r = subprocess.run([self.exe, "txdbuild", "--manifest", os.path.join(self.pkg, "assets", "assets.json"), "--dump", DUMP],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(os.path.join(self.pkg, "assets", "replace", "txd", "loading_screen_spinner.#td"), "rb") as fh:
            d = am.parse_txd(fh.read())
        t = d.textures[0]
        # the game texture's surface, read from the dump (findings/phase3/27 §7)
        self.assertEqual((t.name, t.width, t.height, t.format, t.mips, t.swizzle), ("loading_screen_spinner_i1", 32, 32, 77, 4, 5))
        self.assertEqual(am.check_assets_folder(os.path.join(self.pkg, "assets")), [])


if __name__ == "__main__":
    unittest.main()
