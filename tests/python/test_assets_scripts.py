"""gta6mod.assets, script programs (G-141, sdk/docs/assets.md): name32, the #script rules the runtime applies, the
manifest's "scripts" part, folder checks, listing preprocessing and the g6script build commands.

Offline: synthetic programs laid out like g6script writes them (no game data); the build step runs with a recording
stand-in for g6script. With tools/decomp-rs/target/release/g6script.exe and G6_DUMP: the example package
(sdk/examples/custom_script) is built into a temporary copy and must pass the checks.
"""
import json
import os
import shutil
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SDK = os.path.abspath(os.path.join(HERE, "..", ".."))
REPO = os.path.dirname(SDK)
sys.path.insert(0, os.path.join(SDK, "python"))

from gta6mod import assets as am  # noqa: E402

DUMP = os.environ.get("G6_DUMP")
G6SCRIPT = os.path.join(REPO, "tools", "decomp-rs", "target", "release", "g6script.exe")
EXAMPLE = os.path.join(SDK, "examples", "custom_script")
V = 0x50000000


def rol32(x, r):
    return ((x << r) | (x >> (32 - r))) & 0xFFFFFFFF


def program(h, links=(), code_len=0x40, pad_to=0):
    """RSC8 file of a program: header, page map 0x180, entry 0x1a0, links 0x1b0, code (one page)."""
    nl = len(links) + 1
    code_at = (0x1B0 + nl * 0x18 + 15) & ~15
    vs = max((code_at + code_len + 15) & ~15, pad_to)
    pages = 1 if vs <= 0x10000 or vs % 0x10000 == 0 else 2
    v = bytearray(vs)
    struct.pack_into("<Q", v, 0x08, V + 0x180)
    struct.pack_into("<I", v, 0x10, h)
    struct.pack_into("<H", v, 0x18, 0x6F)
    struct.pack_into("<I", v, 0x24, rol32(h ^ am.NATIVE_KEY_DELTA, 12))
    struct.pack_into("<Q", v, 0xE8, V + code_at)
    struct.pack_into("<I", v, 0xF8, code_len)
    struct.pack_into("<I", v, 0xC8, 1)
    struct.pack_into("<Q", v, 0x100, V + 0x1A0)
    struct.pack_into("<II", v, 0x140, nl, nl)
    struct.pack_into("<Q", v, 0x148, V + 0x1B0)
    v[0x188] = pages
    for i, l in enumerate(links):
        struct.pack_into("<I", v, 0x1B0 + (i + 1) * 0x18 + 8, l)
    return struct.pack("<I4BII", am.RSC8_MAGIC, 0x31, 0x1F, 0, 0, vs | 3, 1) + bytes(v)


class Names(unittest.TestCase):
    def test_name32(self):
        # TOC name32 of named programs (findings/phase3/12 §3)
        self.assertEqual(am.name32("shared"), 0x08D17348)
        self.assertEqual(am.name32("native"), 0x48391B87)
        self.assertEqual(am.script_key("SHARED".lower()), 0x08D17348)
        self.assertEqual(am.script_key("0x08d17348"), 0x08D17348)
        for bad in ("a.b", "Upper", "", "0x123", "x" * 97):
            with self.assertRaises(ValueError):
                am.script_key(bad)
        with self.assertRaises(ValueError):
            am.script_key("0x08d17348", new=True)


class Parse(unittest.TestCase):
    def test_round(self):
        p = am.parse_script(program(0x12345678, [0x08D17348]))
        self.assertEqual((p.hash, p.links, p.entries, len(p.pages)), (0x12345678, [0x08D17348], [(0, 0, 0)], 1))
        p2 = am.parse_script(program(0x12345678, pad_to=0x13000))
        self.assertEqual(p2.pages, [0x10000, 0x3000])

    def test_refusals(self):
        good = program(0x12345678, [0x08D17348])

        def bad(mutate):
            b = bytearray(good)
            mutate(b)
            with self.assertRaises(ValueError):
                am.parse_script(bytes(b))
        bad(lambda b: b.__setitem__(4, 0x03))                               # texture version
        bad(lambda b: struct.pack_into("<I", b, 12, 0x1001))                # physical part
        bad(lambda b: b.extend(b"\0" * 16))                                 # length
        bad(lambda b: struct.pack_into("<I", b, 16 + 0x24, 0))              # native key
        bad(lambda b: struct.pack_into("<H", b, 16 + 0x18, 0x6E))           # format
        bad(lambda b: struct.pack_into("<Q", b, 16 + 0xE8, V + 0x100000))   # code outside
        bad(lambda b: b.__setitem__(16 + 0x188, 2))                         # page map count
        bad(lambda b: struct.pack_into("<I", b, 16 + 0x144, 0))             # no self link
        bad(lambda b: struct.pack_into("<Q", b, 16 + 0x108, V))             # +0x108
        bad(lambda b: struct.pack_into("<I", b, 16 + 0x1A0 + 4, 0x40))      # entry outside the code


class Manifest(unittest.TestCase):
    def test_entries(self):
        ok = [
            {"name": "g6_x", "mode": "add", "listing": "scripts/x.g6s"},
            {"name": "g6_x", "mode": "add", "listing": "scripts/x.g6s", "entry_args": 1, "entry_hash": "0x1234"},
            {"name": "gym", "mode": "replace", "original": True},
            {"name": "0x08d17348", "mode": "replace", "payload": "../shared_modified.bin"},
        ]
        for e in ok:
            self.assertIsNone(am.check_script_entry(e), e)
        bad = [
            {"name": "0x08d17348", "mode": "add", "listing": "x.g6s"},          # new program with a 0x name
            {"name": "g6_x", "mode": "add"},                                    # no listing
            {"name": "g6_x", "mode": "add", "listing": "x", "entry_args": 16},
            {"name": "g6_x", "mode": "add", "listing": "x", "entry_hash": 5},
            {"name": "gym", "mode": "replace"},                                 # neither payload nor original
            {"name": "gym", "mode": "replace", "original": True, "payload": "p"},
            {"name": "gym", "mode": "replace", "listing": "x"},                 # unknown field for replace
            {"name": "gym", "mode": "move", "original": True},
            "gym",
        ]
        for e in bad:
            self.assertIsNotNone(am.check_script_entry(e), e)

    def test_preprocess(self):
        t = "NATIVE {GET_HASH_OF_THIS_SCRIPT_NAME}, 0, 1\n"
        self.assertEqual(am.preprocess_listing(t, {"GET_HASH_OF_THIS_SCRIPT_NAME": 0x1234}), "NATIVE 0x1234, 0, 1\n")
        with self.assertRaises(ValueError):
            am.preprocess_listing(t, {})
        idx = am.native_rvas(os.path.join(SDK, "data", "generated", "natives.index.json"))
        self.assertIn("GET_HASH_OF_THIS_SCRIPT_NAME", idx)
        self.assertNotIn("WAIT", idx, "an unverified native without a handler must not be offered")
        with open(os.path.join(EXAMPLE, "assets", "scripts", "g6_example_hello.g6s"), encoding="utf-8") as fh:
            out = am.preprocess_listing(fh.read(), idx)
        self.assertNotRegex(out, r"\{[A-Z0-9_]+\}")
        self.assertIn(f"NATIVE {idx['GET_HASH_OF_THIS_SCRIPT_NAME']:#x}, 0, 1", out)


class Folder(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="g6_assets_scripts_")

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def write(self, rel, data):
        p = os.path.join(self.tmp, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as fh:
            fh.write(data)

    def test_good_and_bad(self):
        h = am.name32("g6_new")
        self.write("assets.json", json.dumps({"format": 1, "scripts": [
            {"name": "g6_new", "mode": "add", "listing": "scripts/g6_new.g6s"},
            {"name": "gym", "mode": "replace", "original": True}]}).encode())
        self.write("add/script/g6_new.#script", program(h))
        self.assertEqual(am.check_assets_folder(self.tmp), [
            "assets.json lists replace program 'gym' but replace/script/gym.#script is not built "
            "(python -m gta6mod assets scripts <package> --dump <dump>)"])
        self.write("replace/script/gym.#script", program(am.name32("gym"), [0x08D17348]))
        self.assertEqual(am.check_assets_folder(self.tmp), [])
        self.write("replace/script/shared.#script", program(0x11111111))          # header names another program
        self.write("add/script/g6_linked.#script", program(am.name32("g6_linked"), [0x08D17348]))   # a new program with a link
        self.write("add/script/0x08d17348.#script", program(0x08D17348))       # a new program needs a name
        self.write("add/script/notes.txt", b"x")
        probs = am.check_assets_folder(self.tmp)
        self.assertEqual(len(probs), 4, probs)
        self.assertTrue(any("header names program 0x11111111" in p for p in probs))
        self.assertTrue(any("must not link" in p for p in probs))
        self.assertTrue(any("real name" in p for p in probs))
        self.assertTrue(any("not a .#script" in p for p in probs))

    def test_build_commands(self):
        self.write("assets.json", json.dumps({"format": 1, "scripts": [
            {"name": "g6_new", "mode": "add", "listing": "scripts/g6_new.g6s", "entry_args": 1, "entry_hash": "0xabc"},
            {"name": "gym", "mode": "replace", "original": True},
            {"name": "0x08d17348", "mode": "replace", "payload": "work/shared.bin"}]}).encode())
        self.write("scripts/g6_new.g6s", b".code\nF_000000:\n    ENTER 0\n    NATIVE {N_A}, 0, 1\n    DROP\n    LEAVE\n")
        calls = []
        seen_listing = []

        class R:
            returncode, stdout, stderr = 0, "", ""

        def run(cmd, **kw):
            calls.append(cmd)
            if cmd[1] == "new":
                with open(cmd[2], encoding="utf-8") as fh:
                    seen_listing.append(fh.read())
            return R()
        index = os.path.join(self.tmp, "natives.json")
        with open(index, "w", encoding="utf-8") as fh:
            json.dump({"natives": [{"name": "N_A", "status": "observed", "handler_rva": 0x445E0B0}]}, fh)
        out = am.build_scripts(self.tmp, "g6script.exe", dump="D:/dump", repo="R:/repo", natives_index=index, run=run)
        self.assertEqual([os.path.relpath(p, self.tmp).replace("\\", "/") for p in out],
                         ["add/script/g6_new.#script", "replace/script/gym.#script", "replace/script/0x08d17348.#script"])
        self.assertEqual(calls[0][1:2] + calls[0][3:9], ["new", "--name", "g6_new", "--entry-args", "1", "--entry-hash", "0xabc"])
        self.assertIn("NATIVE 0x445e0b0, 0, 1", seen_listing[0])
        self.assertEqual(calls[1][1:4], ["fit", "--hash", f"{am.name32('gym'):#010x}"])
        self.assertEqual(calls[2][1], "fit")
        self.assertTrue(calls[2][2].replace("\\", "/").endswith("work/shared.bin"))
        for c in calls:
            self.assertEqual(c[c.index("--dump") + 1], "D:/dump")
            self.assertEqual(c[c.index("--repo-root") + 1], "R:/repo")
        # a listing outside the folder is refused
        self.write("assets.json", json.dumps({"format": 1, "scripts": [
            {"name": "g6_new", "mode": "add", "listing": "../outside.g6s"}]}).encode())
        with self.assertRaises(ValueError):
            am.build_scripts(self.tmp, "g6script.exe", natives_index=index, run=run)


@unittest.skipUnless(DUMP and os.path.isfile(G6SCRIPT), "needs G6_DUMP and tools/decomp-rs/target/release/g6script.exe")
class ExampleBuild(unittest.TestCase):
    def test_example(self):
        work = tempfile.mkdtemp(prefix="g6_custom_script_")
        try:
            pkg = os.path.join(work, "custom_script")
            shutil.copytree(EXAMPLE, pkg, ignore=shutil.ignore_patterns("add", "replace", "build"))
            folder = os.path.join(pkg, "assets")
            out = am.build_scripts(folder, G6SCRIPT, dump=DUMP, repo=REPO,
                                   natives_index=os.path.join(SDK, "data", "generated", "natives.index.json"))
            self.assertEqual(len(out), 2)
            self.assertEqual(am.check_assets_folder(folder), [])
            with open(os.path.join(folder, "add", "script", "g6_example_hello.#script"), "rb") as fh:
                p = am.parse_script(fh.read())
            self.assertEqual((p.hash, p.links, p.entries), (am.name32("g6_example_hello"), [], [(0, 0, 0)]))
            with open(os.path.join(folder, "replace", "script", "gym.#script"), "rb") as fh:
                g = am.parse_script(fh.read())
            self.assertEqual(g.hash, am.name32("gym"))
        finally:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
