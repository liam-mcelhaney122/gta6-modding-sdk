"""UI content overrides (G-119): gta6mod.ui_content and its agreement with the runtime.

Offline: name32 mapping, RBF0 validation rules, editing with the RBF0 writer, the mods-overlay layout, row lookup
with a fake extractor.
With ``G6_DUMP``: the instruction bytes the runtime's hook relies on (findings/phase5/39_ui_content_override.md) are
re-read from the user's own exe; with the project's extractor also the ammo counter edit on the real row, and with
a built runtime (sdk/runtime/loader/build/gta6mod_runtime.dll) the C++ validator and name mapping are compared with
these on every ui_content row. No game bytes are written to the repository (temporary folders only).
"""
import ctypes
import os
import re
import shutil
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SDK = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import ui_content as uc  # noqa: E402
from gta6mod.formats import rbf  # noqa: E402
from gta6mod.joaat import joaat  # noqa: E402

DUMP = os.environ.get("G6_DUMP")
EXE = os.path.join(DUMP, "game_scarlett_master.exe") if DUMP else None
RUNTIME_DLL = os.environ.get("G6_RUNTIME_DLL") or os.path.join(SDK, "runtime", "loader", "build", "gta6mod_runtime.dll")
TEST_API_H = os.path.join(SDK, "runtime", "loader", "src", "g6rt_test_api.h")
AMMO = "hud/controls/ammo/ammo_counter"


def prefab(id_: str = AMMO, width: float = 242.0, root: str = "rage__fwuiPrefab") -> bytes:
    el = rbf.Element(root, attrs=[rbf.Value.of("Id", id_)])
    obj = rbf.Element("PrefabObject", attrs=[rbf.Value.of("type", "rage__fwuiPanel"), rbf.Value.of("Visible", True)])
    obj.children.append(rbf.Element("LayoutParams", attrs=[rbf.Value.of("maxWidth", width)]))
    obj.children.append(rbf.Element("Label", children=[rbf.Text(b"x\0")]))
    el.children.append(obj)
    return rbf.write(rbf.Document(el, 1))


# The same cases as the runtime self-test (loader_selftest.cpp test_ui_content_pure).
NAME_CASES = [
    ("hud/controls/ammo/ammo_counter.zmt", 0x03C297DD),
    ("HUD\\Controls\\Ammo\\Ammo_Counter.ZMT", 0x03C297DD),
    ("hud/feeds/toast/toast_template.zmt", 0xD749B4B8),
    ("0x03C297DD.zmt", 0x03C297DD),
    ("_unnamed/0x0000018f.zmt", 0x0000018F),
    ("0x03c297d.zmt", joaat("0x03c297d")),
]
BAD_NAMES = ["hud/ammo_counter.xml", "hud/../ammo.zmt", "hud//ammo.zmt", ".zmt", "hud/\x01.zmt", "hud/é.zmt", "./a.zmt",
             "a" * 300 + ".zmt"]


class TestNames(unittest.TestCase):
    def test_name32_of_path(self):
        for rel, h in NAME_CASES:
            self.assertEqual(uc.name32_of_path(rel), h, rel)
        for rel in BAD_NAMES:
            with self.assertRaises(uc.UiContentError, msg=rel):
                uc.name32_of_path(rel)

    def test_prefab_id(self):
        self.assertEqual(uc.name32(AMMO), 0x03C297DD)
        self.assertEqual(uc.name32("/" + AMMO), 0x03C297DD)
        self.assertEqual(uc.name32(AMMO), joaat(AMMO))

    def test_overlay_path(self):
        p = uc.overlay_path("M", AMMO)
        self.assertEqual(p, os.path.join("M", "data", "ui", "ui_content", "hud", "controls", "ammo", "ammo_counter.zmt"))
        with self.assertRaises(uc.UiContentError):
            uc.overlay_path("M", "../x")


class TestValidate(unittest.TestCase):
    def test_valid(self):
        d = prefab()
        doc = uc.validate(d)
        self.assertEqual(doc.root.name, "rage__fwuiPrefab")
        self.assertEqual(uc.root_name(d), "rage__fwuiPrefab")

    def test_refusals(self):
        good = prefab()
        cases = {
            "truncated": good[:-1],
            "magic": b"RBF1" + good[4:],
            "trailing": good + b"\0",
            "too small": b"RBF0",
            "pending attributes": b"RBF0\xfb\xff\x01\x00" + b"\x00\x00\x01\x00A" + b"\x00\x00\x00\x00\x02\x00"
                                  + b"\x01\x60\x01\x00x\x01\x001" + b"\xff\xff",
            "reserved token": b"RBF0\xfb\xff\x01\x00\x00\x00\x01\x00A\x00\x00\x00\x00\x00\x00\xfc\x10",
            "undefined descriptor": b"RBF0\xfb\xff\x01\x00\x00\x00\x01\x00A\x00\x00\x00\x00\x00\x00\x05\x20\xff\xff",
            "non-ASCII name": b"RBF0\xfb\xff\x01\x00\x00\x00\x02\x00\xc3\xa9\x00\x00\x00\x00\x00\x00\xff\xff",
        }
        for what, data in cases.items():
            with self.assertRaises(uc.UiContentError, msg=what):
                uc.validate(data)
        with self.assertRaises(uc.UiContentError):
            uc.validate(b"RBF0" + b"\0" * (uc.MAX_FILE_BYTES))

    def test_depth(self):
        def nest(n):   # by hand: the writer itself refuses more than 256 levels
            head = b"RBF0\xfb\xff\x01\x00" + b"\x00\x00\x01\x00E" + b"\x00" * 6   # element E, defines descriptor 0
            return head + (b"\x00\x00" + b"\x00" * 6) * (n - 1) + b"\xff\xff" * n
        uc.validate(nest(256))
        with self.assertRaises(uc.UiContentError):
            uc.validate(nest(257))


class TestEdit(unittest.TestCase):
    def test_set_number_keeps_type_and_size(self):
        d = prefab(width=242.0)
        new = uc.edit(d, lambda doc: self.assertEqual(uc.set_number(doc, "maxWidth", 300), 242.0))
        self.assertEqual(len(new), len(d))
        self.assertEqual(sum(a != b for a, b in zip(d, new)), 2)   # the double 242.0 -> 300.0 (findings/phase5/35 §2)
        v = uc.find_values(uc.validate(new), "maxWidth")[0][1]
        self.assertEqual((v.type, v.value), (rbf.T_FLOAT, 300.0))

    def test_set_string_and_missing(self):
        new = uc.edit(prefab(), lambda doc: uc.set_string(doc, "type", "rage__fwuiGrid"))
        self.assertEqual(uc.find_values(uc.validate(new), "type")[0][1].value, "rage__fwuiGrid")
        with self.assertRaises(uc.UiContentError):
            uc.edit(prefab(), lambda doc: uc.set_number(doc, "nope", 1))

    def test_root_change_refused(self):
        def rename(doc):
            doc.root.name = "UIScreen"
        with self.assertRaises(uc.UiContentError):
            uc.edit(prefab(), rename)


class TestOverlay(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="g6_uc_")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_install_and_check(self):
        orig = prefab()
        new = uc.edit(orig, lambda doc: uc.set_number(doc, "maxWidth", 300))
        p = uc.install(self.tmp, AMMO, new, original=orig)
        self.assertTrue(p.endswith(os.path.join("ammo", "ammo_counter.zmt")))
        with open(p, "rb") as fh:
            self.assertEqual(fh.read(), new)
        with self.assertRaises(uc.UiContentError):
            uc.install(self.tmp, AMMO, new, overwrite=False)
        with self.assertRaises(uc.UiContentError):
            uc.install(self.tmp, "screens/x", prefab(root="UIScreen"), original=orig)   # root differs
        with self.assertRaises(uc.UiContentError):
            uc.install(self.tmp, "screens/y", b"RBF0junk")
        d = uc.overlay_dir(self.tmp)
        os.makedirs(os.path.join(d, "zz_dup"))
        with open(os.path.join(d, "zz_dup", "0x03c297dd.zmt"), "wb") as fh:
            fh.write(prefab())
        with open(os.path.join(d, "broken.zmt"), "wb") as fh:
            fh.write(new[:-3])
        with open(os.path.join(d, "readme.txt"), "w") as fh:
            fh.write("hi")
        uc.install(self.tmp, "0x00C0FFEE", prefab("unnamed"))
        got = {e.rel: e for e in uc.check_overlay(self.tmp)}
        self.assertTrue(got["hud/controls/ammo/ammo_counter.zmt"].ok)
        self.assertEqual(got["hud/controls/ammo/ammo_counter.zmt"].name32, 0x03C297DD)
        self.assertTrue(got["0x00C0FFEE.zmt"].ok and got["0x00C0FFEE.zmt"].name32 == 0x00C0FFEE)
        self.assertFalse(got["zz_dup/0x03c297dd.zmt"].ok)
        self.assertIn("already taken", got["zz_dup/0x03c297dd.zmt"].why)
        self.assertFalse(got["broken.zmt"].ok)
        self.assertFalse(got["readme.txt"].ok)
        self.assertEqual(sum(e.ok for e in got.values()), 2)


class FakeExtractor:
    def __init__(self, rows):
        self.rows_ = rows

    def rows(self, archive, route):
        assert route == uc.DUMP_ROUTE
        return [{"row": i, "name32": n} for i, (n, _d) in enumerate(self.rows_)]

    def extract(self, archive, route, row):
        return self.rows_[row][1]


class TestReadPrefab(unittest.TestCase):
    def test_lookup_by_name32(self):
        tmp = tempfile.mkdtemp(prefix="g6_uc_dump_")
        try:
            open(os.path.join(tmp, "data.rpf"), "wb").close()
            ex = FakeExtractor([("11111111", prefab("a")), ("03c297dd", prefab()), ("22222222", b"PSIN")])
            self.assertEqual(uc.read_prefab(tmp, AMMO, extractor=ex), prefab())
            with self.assertRaises(uc.UiContentError):
                uc.read_prefab(tmp, "hud/none", extractor=ex)
            ex2 = FakeExtractor([("03c297dd", prefab()), ("03c297dd", prefab())])
            with self.assertRaises(uc.UiContentError):
                uc.read_prefab(tmp, AMMO, extractor=ex2)
            ex3 = FakeExtractor([("22222222", b"PSIN....")])
            with self.assertRaises(uc.UiContentError):
                uc.read_prefab(tmp, "0x22222222", extractor=ex3)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)


# ---------------------------------------------------------------------------------------------- dump
# Instruction bytes cited in findings/phase5/39_ui_content_override.md and pinned in build_consts.hpp.
FACTS = [
    (0x142221460, "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC 18 01 00 00 89 D6 4D 89 C6", "Load prologue: esi = index, r14 = info"),
    (0x1422214BA, "8B 4F 08 E8", "Load: ecx = store+8 (module base), call streaming-index helper"),
    (0x1422214C2, "41 8B 0C 24 E8", "Load: call streaming.info.is_resource"),
    (0x1422214CB, "84 C0 74 31", "Load: resource bit clear -> raw branch 0x142221500"),
    (0x142221500, "49 8B 06 0F B6 08 48 85 C9 74 1A C1 E1 03 31 D2 45 31 FF 48 8D 0C 49 4C 03 7C 10 20 48 83 C2 18 48 39 D1 75 F2 4C 8B 40 08",
     "raw branch: map = [info], count byte, sizes at +0x20 stride 0x18, data = map+8"),
    (0x14222153F, "45 89 F9 48 89 DA 48 89 44 24 20 E8", "r9d = size; call parser.load_object_memory"),
    (0x144D9EDB0, "41 81 E0 FF FF 3F 00 41 81 F8 FF FF 3F 00 74 0E 41 01 C8", "streaming index = base + (index & 0x3fffff)"),
    (0x144EFC8E0, "81 E1 FF FF FF 0F 81 F9 FF FF FF 0F 74 16 48 8B 05", "is_resource: index & 0xfffffff, bit array from [rip]"),
    (0x144EFC8F5, "89 CA C1 EA 05 8B 04 90 0F A3 C8 0F 92 C0 C3", "is_resource: bt word[index >> 5], index"),
    (0x142221190, "45 8B 48 08 4C 8B 81 90 00 00 00 49 89 D2 31 D2 44 89 C8 F7 B1 98 00 00 00", "FindSlot: heads +0x90, buckets +0x98"),
    (0x1422211B8, "48 8B 91 80 00 00 00", "FindSlot: nodes +0x80"),
    (0x1422211E7, "81 E2 FF FF 3F 00", "FindSlot: slot & 0x3fffff"),
    (0x141CA01C1, "48 8D 05", "MetaDataStore ctor: lea rax, vtable 0x1461cf6b0"),
    (0x141CA022A, "48 C7 86 B8 00 00 00 06 00 00 00", "MetaDataStore parser settings flags = 6"),
    (0x1409DF95C, "F6 41 08 02", "load_object_memory: memory path needs settings bit 2"),
    (0x1409DF92C, "41 81 38 50 53 49 4E", "load_object_memory: 'PSIN' -> PSO reader"),
    (0x14135A290, "81 F9 52 42 46 30", "rbf detect: 'RBF0'"),
    (0x145441BC0, "48 89 11 48 89 C8 48 8D 15", "LoadInfo builder: +0 map"),
    (0x145441BCD, "44 89 41 08 48 89 50 10 C3", "LoadInfo builder: +8 index, +0x10 name"),
    (0x142593E22, "C5 FE 6F 43 08", "caller copies the map (0x70 bytes from info+8)"),
    (0x142593E8E, "FF 50 18", "caller: module vtable +0x18 (Load)"),
    (0x1409DA89F, "FF 50 18", "second caller: module vtable +0x18"),
    (0x144EFC7A3, "C6 46 08 01 48 C7 46 18 00 00 00 50", "raw entries get a one-chunk map"),
]
CALLS = [(0x1422214BD, 0x144D9EDB0), (0x1422214C6, 0x144EFC8E0), (0x14222154A, 0x1409DF920), (0x142593E75, 0x145441BC0)]


@unittest.skipUnless(EXE and os.path.isfile(EXE), "set G6_DUMP to your own dump folder")
class TestDumpEvidence(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        from gta6mod.pe import PEImage
        cls.img = PEImage(EXE)
        cls.ib = cls.img.image_base

    def read(self, va, n):
        return self.img.read_rva(va - self.ib, n)

    def test_pinned_bytes(self):
        for va, hexs, what in FACTS:
            want = bytes.fromhex(hexs)
            self.assertEqual(self.read(va, len(want)).hex(" ").upper(), want.hex(" ").upper(), f"0x{va:x}: {what}")

    def test_call_targets(self):
        for at, target in CALLS:
            b = self.read(at, 5)
            self.assertEqual(b[0], 0xE8, hex(at))
            self.assertEqual(at + 5 + struct.unpack_from("<i", b, 1)[0], target, hex(at))
        b = self.read(0x144EFC8EE, 7)
        self.assertEqual(0x144EFC8EE + 7 + struct.unpack_from("<i", b, 3)[0], 0x14ABCC5B0, "is_resource reads the bit-array pointer")

    def test_vtables(self):
        q = lambda va: struct.unpack("<Q", self.read(va, 8))[0]  # noqa: E731
        self.assertEqual(q(0x1461CF6B0 + 0x10), 0x142221190, "MetaDataStore slot 2 = FindSlot")
        self.assertEqual(q(0x1461CF6B0 + 0x18), 0x142221460, "MetaDataStore slot 3 = Load")
        self.assertEqual(q(0x14633C5E0 + 0x18), 0x142221460, "AnimSceneDictionaryStore shares Load (detour filters the store)")

    def test_anchors_in_patterns(self):
        import json
        with open(os.path.join(SDK, "data", "generated", "patterns.1.0.2.1.json"), encoding="utf-8") as fh:
            pats = json.load(fh)
        by = {r["name"]: r for r in pats["patterns"]}
        want = {"streaming.metadata.load": 0x2221460, "streaming.metadata.vtable": 0x61CF6B0,
                "streaming.metadata.find_slot": 0x2221190, "streaming.info.is_resource": 0x4EFC8E0,
                "streaming.info.resource_bits": 0xABCC5B0}
        from gta6mod.pattern import fixed_tls_loads
        for name, rva in want.items():
            self.assertIn(name, by)
            sig = by[name]["signature"]
            self.assertTrue(sig, name)
            self.assertEqual(by[name]["expected_rva"], rva, name)
            self.assertFalse(fixed_tls_loads(sig), f"{name}: signature pins a gs:[0x58] load")


def _extractor_or_skip(tc):
    try:
        return uc.RepoExtractor()
    except uc.UiContentError as e:
        tc.skipTest(str(e))


@unittest.skipUnless(DUMP and os.path.isfile(os.path.join(DUMP, "data.rpf")), "set G6_DUMP to your own dump folder")
class TestDumpRows(unittest.TestCase):
    def test_ammo_counter_edit(self):
        with _extractor_or_skip(self) as ex:
            data = uc.read_prefab(DUMP, AMMO, extractor=ex)
        self.assertEqual(uc.root_name(data), "rage__fwuiPrefab")
        new = uc.edit(data, lambda doc: uc.set_number(doc, "maxWidth", 300.0))
        self.assertEqual(len(new), len(data))
        self.assertEqual(sum(a != b for a, b in zip(data, new)), 2)
        tmp = tempfile.mkdtemp(prefix="g6_uc_mods_")
        try:
            uc.install(tmp, AMMO, new, original=data)
            ok = [e for e in uc.check_overlay(tmp) if e.ok]
            self.assertEqual([(e.rel, e.name32, e.root) for e in ok], [(AMMO + ".zmt", 0x03C297DD, "rage__fwuiPrefab")])
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    @unittest.skipUnless(os.path.isfile(RUNTIME_DLL), "build the runtime first (sdk/runtime/loader/build.cmd)")
    def test_runtime_agrees_on_every_row(self):
        api = _RuntimeTestApi()
        archive = os.path.join(DUMP, uc.DUMP_ARCHIVE)
        n = named = 0
        with _extractor_or_skip(self) as ex:
            for r in ex.rows(archive, uc.DUMP_ROUTE):
                data = ex.extract(archive, uc.DUMP_ROUTE, r["row"])
                ok, root, why = api.rbf0_check(data)
                self.assertTrue(ok, f"row {r['row']}: runtime refuses a game file: {why}")
                self.assertEqual(root, uc.validate(data).root.name, f"row {r['row']}")
                for cut in (len(data) - 1, len(data) // 2):   # truncations: both refuse
                    self.assertFalse(api.rbf0_check(data[:cut])[0], f"row {r['row']} cut at {cut}")
                    with self.assertRaises(uc.UiContentError):
                        uc.validate(data[:cut])
                if r.get("name"):
                    h = api.name32(r["name"] + ".zmt")
                    self.assertEqual(h, int(r["name32"], 16), r["name"])
                    self.assertEqual(uc.name32(r["name"]), h, r["name"])
                    named += 1
                h = api.name32(f"0x{r['name32']}.zmt")
                self.assertEqual(h, int(r["name32"], 16))
                n += 1
        self.assertEqual(n, 1168)
        self.assertGreater(named, 1000)


class _RuntimeTestApi:
    """rbf0_check / ui_name32 from the built runtime's g6rt_get_test_api table (autostart disabled)."""

    def __init__(self):
        with open(TEST_API_H, encoding="utf-8") as fh:
            body = fh.read().split("typedef struct g6rt_test_api {", 1)[1].split("} g6rt_test_api;", 1)[0]
        body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
        names = []   # one function pointer per member declaration (parameters such as `void (*fn)(...)` are not members)
        for decl in body.split(";"):
            m = re.search(r"\(\*(\w+)\)", decl)
            if m:
                names.append(m.group(1))
        os.environ["G6RT_NO_AUTOSTART"] = "1"
        self.dll = ctypes.CDLL(RUNTIME_DLL)
        get = self.dll.g6rt_get_test_api
        get.restype = ctypes.c_void_p
        table = get()
        size = ctypes.c_uint32.from_address(table).value
        if size != 8 + 8 * len(names):   # the DLL was built from another version of g6rt_test_api.h
            raise unittest.SkipTest(f"{RUNTIME_DLL} is stale (test table {size} bytes, header wants {8 + 8 * len(names)}); rebuild it")
        slot = lambda name: ctypes.c_void_p.from_address(table + 8 + 8 * names.index(name)).value  # noqa: E731
        self._check = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t,
                                       ctypes.c_char_p, ctypes.c_size_t)(slot("rbf0_check"))
        self._name = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_char_p, ctypes.POINTER(ctypes.c_uint32), ctypes.c_char_p,
                                      ctypes.c_size_t)(slot("ui_name32"))

    def rbf0_check(self, data: bytes):
        root, why = ctypes.create_string_buffer(160), ctypes.create_string_buffer(200)
        ok = self._check(data, len(data), root, 160, why, 200)
        return ok == 1, root.value.decode("ascii", "replace"), why.value.decode("ascii", "replace")

    def name32(self, rel: str) -> int:
        h, why = ctypes.c_uint32(), ctypes.create_string_buffer(200)
        if self._name(rel.encode("ascii"), ctypes.byref(h), why, 200) != 1:
            raise uc.UiContentError(why.value.decode())
        return h.value


@unittest.skipUnless(os.path.isfile(RUNTIME_DLL), "build the runtime first (sdk/runtime/loader/build.cmd)")
class TestRuntimeParity(unittest.TestCase):
    """Offline: the runtime's name mapping and validator agree with this module on synthetic inputs."""

    def test_names_and_docs(self):
        api = _RuntimeTestApi()
        for rel, h in NAME_CASES:
            self.assertEqual(api.name32(rel), h, rel)
        for rel in BAD_NAMES:
            if all(ord(c) < 0x80 for c in rel):
                with self.assertRaises(uc.UiContentError, msg=rel):
                    api.name32(rel)
        for d in (prefab(), prefab(root="UIScreen"), prefab()[:-1], b"RBF1" + prefab()[4:], prefab() + b"\0"):
            ok, root, why = api.rbf0_check(d)
            try:
                uc.validate(d)
                py = True
            except uc.UiContentError:
                py = False
            self.assertEqual(ok, py, why)


if __name__ == "__main__":
    unittest.main()
