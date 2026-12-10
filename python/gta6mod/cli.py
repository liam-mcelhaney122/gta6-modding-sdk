"""gta6mod command line.

  python -m gta6mod info     <dump_dir>
  python -m gta6mod rpf9     <file.rpf>...
  python -m gta6mod rds5     <file.ttpf>...
  python -m gta6mod joaat    <string>...
  python -m gta6mod anchors  verify   --exe <game_scarlett_master.exe>
  python -m gta6mod anchors  sign     --exe <exe> [--write] [--force]
  python -m gta6mod anchors  manifest --exe <exe> -o manifest.json
  python -m gta6mod patterns check    --exe <exe>        (CI gate: every pattern matches once)
  python -m gta6mod patterns list     [--confidence high]
  python -m gta6mod patterns resolve  --exe <exe> --name <anchor> [--name ...]
  python -m gta6mod natives  [--status unverified|verified]
  python -m gta6mod ui-content name  <prefab>...
  python -m gta6mod ui-content get   <prefab> --dump <dump_dir> -o <out.zmt | out.xml>
  python -m gta6mod ui-content put   <prefab> --mods <mods_dir> --file <new.zmt | new.xml> [--original <old.zmt>]
  python -m gta6mod ui-content check --mods <mods_dir>      (what the runtime's [ui] content_overrides will load)
  python -m gta6mod assets   name64 <dictionary>...      (the TxdStore key of a dictionary name)
  python -m gta6mod assets   check  <package or assets folder>   (sdk/docs/assets.md)
  python -m gta6mod assets   ls     <file.#td | file.#script>   (textures of a dictionary, or a program's summary)
  python -m gta6mod assets   name32 <program>...         (the ScriptStore key of a program name)
  python -m gta6mod assets   scripts <package or assets folder> --dump <dump> [--g6script PATH]
                                                          (build the manifest's "scripts" part with g6script)
  python -m gta6mod run      <mod.py> [--ms 5000] [--backend mock|cabi:<dll>] [--press INPUT_CONTEXT@1000[+HOLD]]
                             [--damage N@MS] [--wanted N@MS] [--waypoint X,Y,Z@MS]   (scenario.py)
                             [--ui-click LABEL@MS] [--ui-set LABEL=VALUE@MS] [--ui-menu 0|1@MS] [--print-ui]
                             [--print-draw]   (the last frame the game was asked to draw, gta6mod.draw)
                             [--press PAD_RB@MS] [--axis PAD_LT=0:1@MS+RAMP] [--focus 0|1@MS] [--input-menu 0|1@MS]
                             [--larp-page 0|1|2@MS] [--input-ini FILE]   (host input, docs/input.md)
                             [--vehicle driver|passenger|pilot|exit@MS] [--pause 0|1@MS] [--pedal V@MS]
                             (the mock car, docs/vehicle.md)
                             [--phone open|close|SCREEN@MS]   (the mock phone app, docs/ui_apps.md)
"""
from __future__ import annotations

import argparse
import json
import os
import runpy
import sys

from . import GAME_BUILD, __version__
from .joaat import joaat

KNOWN_EXE_SHA256 = {
    "e95020b2fa4a721db3df59fdecf75621730ac559d8835252f6c3b658d5a08993": "1.0.2.1 (Xbox Series, GDK)",
}


def _print(obj) -> None:
    print(json.dumps(obj, indent=2, default=lambda o: hex(o) if isinstance(o, int) else str(o)))


def cmd_info(a) -> int:
    from .formats.rpf9 import read_rpf9_header
    from .pe import PEImage

    exe = os.path.join(a.dump, "game_scarlett_master.exe")
    img = PEImage(exe)
    print(f"exe       : {exe}")
    print(f"sha256    : {img.sha256}")
    print(f"build     : {KNOWN_EXE_SHA256.get(img.sha256, 'UNKNOWN BUILD - anchors/natives may not apply')}")
    print(f"functions : {len(img.functions())} (.pdata)")
    print(f"sections  : {', '.join(s.name for s in img.sections)}")
    print("archives  :")
    for root, _dirs, files in os.walk(a.dump):
        for f in sorted(files):
            if f.lower().endswith(".rpf"):
                p = os.path.join(root, f)
                try:
                    h = read_rpf9_header(p)
                    print(f"  {os.path.relpath(p, a.dump):55} entries={h.entry_count:<6} key={h.key_id:#010x} "
                          f"toc_transform={'on' if h.toc_transform_enabled else 'off'}(codec {h.codec_descriptor_id}) "
                          f"sentinel={'ok' if h.sentinel_ok else 'DIFF'}")
                except ValueError as e:
                    print(f"  {f}: {e}")
    return 0


def cmd_rpf9(a) -> int:
    from .formats.rpf9 import read_rpf9_header
    for p in a.files:
        _print({"file": p, **read_rpf9_header(p).to_dict()})
    return 0


def cmd_rds5(a) -> int:
    from .formats.rds5 import read_rds5_header
    for p in a.files:
        h = read_rds5_header(p, max_records=8)
        _print({"file": p, "header": h.to_dict() if h else "raw (no RDS5 header)"})
    return 0


def cmd_joaat(a) -> int:
    for s in a.strings:
        h = joaat(s)
        print(f"{s:30} 0x{h:08X}  {h - (1 << 32) if h & 0x80000000 else h}")
    return 0


def cmd_anchors(a) -> int:
    from . import anchors as A
    from .pe import PEImage

    img = PEImage(a.exe)
    if img.sha256 not in KNOWN_EXE_SHA256:
        print(f"warning: exe {img.sha256[:16]}… is not a known build; verifying signatures anyway", file=sys.stderr)
    items, src = A.load_anchors(GAME_BUILD, img.image_base, a.source)
    print(f"{len(items)} anchors from {src}", file=sys.stderr)
    if a.action == "sign":
        report = A.sign_all(img, items, force=a.force)
        for k, v in report.items():
            print(f"  {k:40} {v}")
        if a.write:
            if src.endswith((".yaml", ".yml")):
                print("refusing to rewrite a YAML re-db file; pass --source to a JSON seed", file=sys.stderr)
                return 1
            meta = json.load(open(src, encoding="utf-8")).get("_meta", {})
            A.save_seed(items, src, meta, img.image_base)
            print(f"wrote signatures to {src}")
        return 0
    if a.action == "verify":
        rows = A.verify_all(img, items)
        bad = 0
        for r in rows:
            exp = f"{r['expected_rva']:#x}" if r["expected_rva"] is not None else "-"
            got = f"{r['resolved_rva']:#x}" if r["resolved_rva"] is not None else "-"
            print(f"  {r['status']:12} {r['name']:40} expected {exp:>11} resolved {got:>11} [{r['confidence']}]")
            bad += r["status"] not in ("ok",)
        print(f"{len(rows) - bad}/{len(rows)} anchors resolve uniquely to their recorded address")
        return 1 if bad else 0
    if a.action == "manifest":
        man = A.build_manifest(img, items, GAME_BUILD)
        with open(a.output, "w", encoding="utf-8") as fh:
            json.dump(man, fh, indent=2)
        print(f"wrote {a.output} ({len(man['anchors'])} anchors)")
        return 0
    return 2


def cmd_patterns(a) -> int:
    from . import patterns as P
    from .pe import PEImage

    if a.action == "check":
        if not a.exe:
            print("patterns check needs --exe", file=sys.stderr)
            return 2
        return P.check(a.exe)
    if a.action == "list":
        doc, _ = P.load_index()
        for e in doc["patterns"]:
            if a.confidence and e.get("confidence") != a.confidence:
                continue
            print(f"  {e['name']:44} {e['kind']:8} {e.get('expected_rva') if e.get('expected_rva') is None else hex(e['expected_rva']):>12} "
                  f"{'unsigned' if e.get('unsigned') else e['signature'][:48]}")
        return 0
    if a.action == "resolve":
        if not a.exe or not a.name:
            print("patterns resolve needs --exe and --name", file=sys.stderr)
            return 2
        doc, _ = P.load_index()
        by = {e["name"]: e for e in doc["patterns"]}
        img = PEImage(a.exe)
        bad = 0
        for name in a.name:
            e = by.get(name)
            if e is None:
                print(f"  {name}: no such anchor")
                bad += 1
                continue
            rva, status = P.resolve(img, e)
            print(f"  {status:10} {name:44} -> {'-' if rva is None else hex(rva)}")
            bad += status != "ok"
        return 1 if bad else 0
    return 2


def cmd_natives(a) -> int:
    from .natives import BY_HASH
    for h, (ns, name, sig, status) in sorted(BY_HASH.items(), key=lambda kv: (kv[1][0], kv[1][1])):
        if a.status and status != a.status:
            continue
        print(f"0x{h:016X}  {ns:12} {name:34} {sig:14} {status}")
    return 0


def cmd_ui_content(a) -> int:
    from . import ui_content as uc
    from .formats import rbf
    need = {"name": ("prefab",), "get": ("prefab", "dump", "output"), "put": ("prefab", "mods", "file"), "check": ("mods",)}
    missing = [k for k in need[a.action] if not getattr(a, k)]
    if missing or (a.action in ("get", "put") and len(a.prefab) != 1):
        print(f"ui-content {a.action}: needs {', '.join(need[a.action])} (one prefab for get/put)", file=sys.stderr)
        return 2
    try:
        if a.action == "name":
            for p in a.prefab or []:
                print(f"0x{uc.name32(p):08x}  {p}")
            return 0
        if a.action == "get":
            data = uc.read_prefab(a.dump, a.prefab[0])
            if a.output.lower().endswith(".xml"):
                with open(a.output, "w", encoding="utf-8", newline="\n") as fh:
                    fh.write(rbf.to_typed_xml(rbf.parse(data)))
            else:
                with open(a.output, "wb") as fh:
                    fh.write(data)
            print(f"{a.prefab[0]}: {len(data)} bytes, root {uc.root_name(data)} -> {a.output}")
            return 0
        if a.action == "put":
            if a.file.lower().endswith(".xml"):
                with open(a.file, encoding="utf-8") as fh:
                    data = rbf.write(rbf.from_typed_xml(fh.read()))
            else:
                with open(a.file, "rb") as fh:
                    data = fh.read()
            original = None
            if a.original:
                with open(a.original, "rb") as fh:
                    original = fh.read()
            print(uc.install(a.mods, a.prefab[0], data, original=original))
            return 0
        bad = 0
        for e in uc.check_overlay(a.mods):
            bad += not e.ok
            name = "-" if e.name32 is None else f"0x{e.name32:08x}"
            print(f"{'ok  ' if e.ok else 'SKIP'} {name} {e.rel}" + (f"  root {e.root}, {e.size} bytes" if e.ok else f"  ({e.why})"))
        return 1 if bad else 0
    except (uc.UiContentError, rbf.RbfError, OSError) as e:
        print(f"ui-content: {e}", file=sys.stderr)
        return 1


def cmd_assets(a) -> int:
    from . import assets as am
    try:
        if a.action == "name64":
            for n in a.args:
                print(f"0x{am.dictionary_key(n):016x}  {n}")
            return 0
        if a.action == "name32":
            for n in a.args:
                print(f"0x{am.script_key(n):08x}  {n}")
            return 0
        if a.action == "scripts":
            repo = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
            g6s = a.g6script or os.path.join(repo, "tools", "decomp-rs", "target", "release", "g6script.exe")
            if not os.path.isfile(g6s):
                print(f"assets: g6script not found at {g6s} (cargo build --release in tools/decomp-rs, or --g6script)", file=sys.stderr)
                return 1
            index = os.path.join(repo, "sdk", "data", "generated", "natives.index.json")
            for target in a.args:
                folders = am.package_asset_folders(target) if os.path.isfile(os.path.join(target, "mod.json")) else [target]
                for f in folders:
                    for out in am.build_scripts(f, g6s, dump=a.dump, repo=repo if os.path.isdir(os.path.join(repo, "re-db")) else None,
                                                natives_index=index):
                        print(f"built {out}")
            return 0
        if a.action == "ls":
            for f in a.args:
                if f.lower().endswith(am.SCRIPT_EXT):
                    with open(f, "rb") as fh:
                        pr = am.parse_script(fh.read())
                    print(f"{f}: program 0x{pr.hash:08x}, {pr.size:#x} bytes, pages {[hex(x) for x in pr.pages]}, "
                          f"links {[f'0x{x:08x}' for x in pr.links]}, entries {[(hex(h), hex(o), n) for h, o, n in pr.entries]}")
                    continue
                with open(f, "rb") as fh:
                    d = am.parse_txd(fh.read())
                print(f"{f}: virtual {d.virtual_size:#x}, physical {d.physical_size:#x}, {len(d.textures)} texture(s)")
                for t in d.textures:
                    print(f"  {t.name}  {t.width}x{t.height} format {t.format} mips {t.mips} swizzle {t.swizzle} {t.size} bytes")
            return 0
        bad = 0
        for target in a.args:
            folders = am.package_asset_folders(target) if os.path.isfile(os.path.join(target, "mod.json")) else [target]
            if not folders:
                print(f"{target}: no component of type assets in mod.json")
            for f in folders:
                problems = am.check_assets_folder(f)
                bad += len(problems)
                print(f"{f}: {'ok' if not problems else f'{len(problems)} problem(s)'}")
                for pr in problems:
                    print(f"  {pr}")
        return 1 if bad else 0
    except (ValueError, OSError) as e:
        print(f"assets: {e}", file=sys.stderr)
        return 1


def cmd_run(a) -> int:
    from . import runtime, script

    if a.backend == "mock":
        rt = runtime.use_mock()
    elif a.backend.startswith("cabi:"):
        rt = runtime.use_cabi(a.backend[5:], allow_unverified=a.allow_unverified)
    else:
        print(f"unknown backend {a.backend}", file=sys.stderr)
        return 2
    from . import scenario

    events = [scenario.parse(kind, spec) for kind in scenario.KINDS for spec in getattr(a, kind) or []]
    backend = rt.backend
    needs = {"press": "press_control", "damage": "damage_player", "wanted": "set_wanted", "waypoint": "set_waypoint",
             "axis": "set_axis", "focus": "input_event", "input_menu": "input_event", "larp_page": "input_event",
             "vehicle": "vehicle_event", "pause": "pause_event", "pedal": "set_pedal", "phone": "phone_event"}

    def supported(e) -> bool:
        if e.kind.startswith("ui_"):
            return backend.ui is not None and getattr(backend.ui, "is_mock", True)
        if e.kind == "press" and isinstance(e.value, str):   # a host pad button / key (scenario.apply: press_input)
            return hasattr(backend, "press_input")
        return hasattr(backend, needs[e.kind])
    unsupported = sorted({e.kind for e in events if not supported(e)})
    if unsupported:
        print(f"note: backend {a.backend} ignores scenario events: {', '.join(unsupported)}", file=sys.stderr)
        events = [e for e in events if supported(e)]
    if a.input_ini:
        if not hasattr(backend, "input_config"):
            print(f"note: backend {a.backend} ignores --input-ini", file=sys.stderr)
        else:
            backend.input_config(a.input_ini)
    runpy.run_path(a.mod, run_name="__gta6mod__")
    sched = script.scheduler()
    t = scenario.drive(sched, backend, a.ms, events)
    alive = [s.name for s in sched.scripts if not s.done]
    errors = [s.name for s in sched.scripts if s.error]
    print(f"ran {t} ms; {rt.call_count} native calls; live scripts: {alive}; errored: {errors}")
    if a.print_ui and backend.ui is not None and hasattr(backend.ui, "transcript"):
        print("last UI frame:")
        print(backend.ui.transcript, end="")
    if a.print_draw and getattr(backend, "draw", None) is not None and hasattr(backend.draw, "last_frame"):
        print("last draw frame:")
        print(backend.draw.last_frame, end="")
    stop_errors = sched.stop()  # unload: the stop event switches toggles off and cancels the scripts
    print(f"stop event: {len(stop_errors)} cleanup error(s)")
    return 1 if errors or stop_errors else 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="gta6mod", description=f"GTA VI modding SDK v{__version__} (game build {GAME_BUILD})")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info"); p.add_argument("dump"); p.set_defaults(fn=cmd_info)
    p = sub.add_parser("rpf9"); p.add_argument("files", nargs="+"); p.set_defaults(fn=cmd_rpf9)
    p = sub.add_parser("rds5"); p.add_argument("files", nargs="+"); p.set_defaults(fn=cmd_rds5)
    p = sub.add_parser("joaat"); p.add_argument("strings", nargs="+"); p.set_defaults(fn=cmd_joaat)
    p = sub.add_parser("anchors"); p.add_argument("action", choices=["verify", "sign", "manifest"])
    p.add_argument("--exe", required=True); p.add_argument("--source"); p.add_argument("--write", action="store_true")
    p.add_argument("--force", action="store_true"); p.add_argument("-o", "--output", default="address_manifest.json")
    p.set_defaults(fn=cmd_anchors)
    p = sub.add_parser("patterns"); p.add_argument("action", choices=["check", "list", "resolve"])
    p.add_argument("--exe"); p.add_argument("--name", action="append"); p.add_argument("--confidence")
    p.set_defaults(fn=cmd_patterns)
    p = sub.add_parser("natives"); p.add_argument("--status"); p.set_defaults(fn=cmd_natives)
    p = sub.add_parser("ui-content", help="UI content overrides (sdk/docs/ui_content.md)")
    p.add_argument("action", choices=["name", "get", "put", "check"]); p.add_argument("prefab", nargs="*")
    p.add_argument("--dump"); p.add_argument("--mods"); p.add_argument("--file"); p.add_argument("--original")
    p.add_argument("-o", "--output")
    p.set_defaults(fn=cmd_ui_content)
    p = sub.add_parser("assets", help="mod asset packages (sdk/docs/assets.md)")
    p.add_argument("action", choices=["name64", "name32", "check", "ls", "scripts"]); p.add_argument("args", nargs="+")
    p.add_argument("--dump", help="scripts: the dump folder (game_scarlett_master.exe, script.rpf, pack/)")
    p.add_argument("--g6script", help="scripts: path of g6script.exe (default tools/decomp-rs/target/release)")
    p.set_defaults(fn=cmd_assets)
    p = sub.add_parser("run"); p.add_argument("mod"); p.add_argument("--ms", type=int, default=5000)
    p.add_argument("--backend", default="mock"); p.add_argument("--allow-unverified", action="store_true")
    p.add_argument("--press", action="append", help="CONTROL@MS[+HOLD], e.g. INPUT_CONTEXT@1008 or INPUT_CONTEXT@1008+600, or a "
                   "host input PAD_RB@MS / KEY_2@MS[+HOLD] (mock only)")
    p.add_argument("--damage", action="append", help="N@MS: hurt the player ped and its vehicle (mock only)")
    p.add_argument("--wanted", action="append", help="N@MS: set the wanted level (mock only)")
    p.add_argument("--waypoint", action="append", help="X,Y,Z@MS: set the map waypoint (mock only)")
    p.add_argument("--ui-click", dest="ui_click", action="append", help="LABEL@MS: click the widget LABEL (mock UI)")
    p.add_argument("--ui-set", dest="ui_set", action="append", help="LABEL=VALUE@MS: set the widget LABEL (mock UI)")
    p.add_argument("--ui-menu", dest="ui_menu", action="append", help="0|1@MS: hide/show the menu (mock UI)")
    p.add_argument("--print-ui", dest="print_ui", action="store_true", help="print the last UI frame's transcript")
    p.add_argument("--print-draw", dest="print_draw", action="store_true",
                   help="print the draw transcript of the last tick (gta6mod.draw; mock backends)")
    p.add_argument("--axis", action="append", help="PAD_LT=FROM:TO@MS[+RAMP]: ramp a trigger or stick half-axis (mock)")
    p.add_argument("--focus", action="append", help="0|1@MS: the game window loses / regains the foreground (mock)")
    p.add_argument("--input-menu", dest="input_menu", action="append", help="0|1@MS: the overlay menu has the input (mock)")
    p.add_argument("--larp-page", dest="larp_page", action="append", help="0|1|2@MS: simulated LarpCity input page (mock; 2 = extension 2)")
    p.add_argument("--input-ini", dest="input_ini", help="gta6mod_input.ini for the mock input layer (read, saved on request)")
    p.add_argument("--vehicle", action="append", help="driver|passenger|pilot|exit@MS: the player's seat in the mock car (mock)")
    p.add_argument("--pause", action="append", help="0|1@MS: the game's pause (mock)")
    p.add_argument("--pedal", action="append", help="V@MS: the player's drive input -1..1 (mock)")
    p.add_argument("--phone", action="append", help="open|close|SCREEN@MS: the mock phone app (SCREEN: a name or 0x hash)")
    p.set_defaults(fn=cmd_run)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
