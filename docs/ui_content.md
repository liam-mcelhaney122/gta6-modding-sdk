# UI content overrides (`gta6mod.ui_content`, `[ui] content_overrides`)

Replace a fwui prefab, screen, flow or animation of GTA VI 1.0.2.1 (the `data/ui/ui_content` rows, `.zmt`, RBF0
binary XML) with an edited copy. **Nothing of this has run in game yet.** The offline parts are tested; whether an
edited prefab appears on screen is the open live check (G-119, `findings/phase5/39_ui_content_override.md`).

## Why a separate mechanism

ui_content rows are MetaDataStore entries registered from the archive index when `data.rpf` mounts, and the game
requests them by name hash, not by path. A loose file in the mods/ overlay therefore does not replace them (it does
for files loaded by path, such as `platform:/data/ui/loose/...`). The runtime replaces them at load time instead: it
detours MetaDataStore::Load and, for the row whose name32 has a validated replacement, parses the replacement instead
of the bytes read from the archive.

## Workflow

Everything below reads your own dump and writes only into your mods folder. The SDK contains no game data.

```powershell
$env:PYTHONPATH = "$PWD\sdk\python"
$dump = "C:\path\to\GTA6.Xbox.v1.0.2.1"
$mods = "C:\path\to\runtime\mods"

# 1. the original, as binary and as editable typed XML
python -m gta6mod ui-content get hud/controls/ammo/ammo_counter --dump $dump -o ammo_counter.zmt
python -m gta6mod ui-content get hud/controls/ammo/ammo_counter --dump $dump -o ammo_counter.xml
# 2. edit ammo_counter.xml (keep the element names and the _t type letters), then install it
python -m gta6mod ui-content put hud/controls/ammo/ammo_counter --mods $mods --file ammo_counter.xml --original ammo_counter.zmt
# 3. what the runtime will accept from that folder
python -m gta6mod ui-content check --mods $mods
```

The same from Python:

```python
from gta6mod import ui_content as uc

data = uc.read_prefab(dump, "hud/controls/ammo/ammo_counter")              # RBF0 bytes, validated
new = uc.edit(data, lambda doc: uc.set_number(doc, "maxWidth", 300.0))     # parse, change, RBF0 writer, validate
uc.install(mods, "hud/controls/ammo/ammo_counter", new, original=data)     # -> <mods>\data\ui\ui_content\hud\...
for e in uc.check_overlay(mods):
    print(e.ok, hex(e.name32 or 0), e.rel, e.root or e.why)
```

Then enable it in `gta6mod_runtime.ini` (next to the runtime DLL):

```ini
[runtime]
mode=full
[ui]
content_overrides=1
content_root=C:\path\to\runtime\mods     ; empty: [vfs] root, else <runtime folder>\mods
[guard]
offline_attested=1                      ; substitution happens only while the single-player guard is open
```

## Rules (shared by the SDK and the runtime)

| rule | value |
|---|---|
| location | `<mods>/data/ui/ui_content/<prefab id>.zmt` (the mods overlay layout, mirroring `platform:/`) |
| name32 | joaat of the lower-case prefab id with `/` separators: `hud/controls/ammo/ammo_counter` -> `0x03c297dd`, `hud/feeds/toast/toast_template` -> `0xd749b4b8` |
| unnamed rows | a last path component `0x<8 hex digits>.zmt` gives the name32 directly (`0x03c297dd.zmt`) |
| refused paths | other extensions, empty / `.` / `..` components, characters outside printable ASCII, more than 240 characters |
| duplicates | sorted by path; the first file for a name32 wins, later ones are skipped |
| bounds | 8 bytes .. 16 MiB per file (the largest ui_content row is 2,372,401 bytes), 64 MiB and 512 files in all |
| format | RBF0 with the rules of `gta6mod.formats.rbf.parse`: one root element, exact consumption, descriptors defined in first-use order, ASCII names, attribute counts honoured, depth <= 256, no reserved tokens |
| at load time | the original must be a raw (non-resource) RBF0 row and its root element must equal the replacement's (e.g. `rage__fwuiPrefab`); otherwise the original is kept and the reason is logged once |
| when | only loads that happen after the runtime installed the hook, and only while the single-player guard is open |

`check_overlay` and the runtime's own scan apply the same rules; `sdk/tests/python/test_ui_content.py` compares the
two implementations on every ui_content row of the dump.

## API

| function | does |
|---|---|
| `name32(prefab)`, `name32_of_path(rel)` | the row's name32 (raises `UiContentError` for a refused path) |
| `overlay_dir(mods)`, `overlay_path(mods, prefab)` | where the runtime looks |
| `validate(data)` -> `rbf.Document` | RBF0 rules + size bounds |
| `root_name(data)` | the root element name the runtime compares |
| `edit(data, fn)` | parse, `fn(doc)`, write with the RBF0 writer, validate; the root may not change |
| `find_values(doc, name)`, `set_number(doc, name, value, index=0)`, `set_string(...)` | small editing helpers (type and width are kept) |
| `install(mods, prefab, data, original=None, overwrite=True)` | validate and write (atomic replace) |
| `check_overlay(mods)` -> `[OverlayEntry]` | what the runtime will load or skip, and why |
| `read_prefab(dump, prefab, extractor=None)` | the row from your dump (`data.rpf` row 21) |

`read_prefab` needs an RPF9 extractor. In the project checkout it uses `tools/phase3/native_extract.py` (rpf9go);
the published SDK does not ship one, so pass `extractor=` (an object with `rows(archive, route)` returning
`[{"row", "name32"}]` and `extract(archive, route, row)` returning bytes), or extract the row yourself and start
from that file. The RBF0 reader/writer and typed XML are `gta6mod.formats.rbf`
(`python -m gta6mod.formats.rbf decompile|compile|check`).

## Status and limits

- Static evidence and offline tests only (see the findings). Unknown until a live run: that the edited prefab is
  visible, which thread calls Load, and whether a prefab that was loaded before the runtime was injected is loaded
  again later (until then the original stays in use).
- Only MetaDataStore rows are covered, and only raw RBF0 ones. Scaleform movies (`.gfx`), textures and text are not.
- Whether the game accepts every structurally valid edit is unknown: the validator checks the file format, not the
  meaning of the fields. Keep edits small and keep the root type.
