# Mod assets: textures and script programs (replace and add)

A mod brings its own textures and script programs in an `assets` component. The SDK builds them into texture
dictionaries (`#td`) and program resources (`#script`) and the runtime hands them to the game. Evidence and limits:
`findings/phase3/27_custom_assets.md` (textures, gap G-140) and `findings/phase4/13_script_store.md` (programs, gap
G-141). Neither is checked in game yet: every runtime switch is off by default. Script programs: see
[Script programs](#script-programs) below.

## What works how

| | replace a game texture | add a new dictionary |
|---|---|---|
| file | `assets/replace/txd/<dictionary>.#td` | `assets/add/txd/<name>.#td` |
| holds | only the textures it replaces, same names as in the game dictionary | any textures |
| rule | each texture must have the game texture's exact surface: format, size, mip count, swizzle (the builder takes them from the game) | none beyond the formats below |
| runtime | `[assets] replace=1`: when the game loads that dictionary, the runtime copies the mod's surfaces over the game's in the game's own buffer, then the game places it as usual | `[assets] add_new=1`: registers the file through the game's loose-file streaming path under the name64 of `<name>`; needs `[vfs] path_map` (G-008) |
| when visible | the next time the game loads that dictionary (not while it stays resident) | after a request by name, e.g. `REQUEST_STREAMED_TXD("<name>")` |

Both need `[runtime] mode=full` and the single-player guard. A replacement whose surface differs is left out and
logged; the game's texture stays.

`<dictionary>` is the dictionary's name in lower case (for example `loading_screen_spinner`) or, for a dictionary the
name table does not know, `0x` + its 16-digit name64. `python -m gta6mod assets name64 <name>` prints the key.

## The package

```
my_mod/
  mod.json                      components: [{ "type": "assets", "path": "assets" }]
  assets/
    assets.json                 what to build (below)
    src/*.png | *.dds           your images
    replace/txd/*.#td           built
    add/txd/*.#td               built
```

`assets.json`, format 1:

```json
{
  "format": 1,
  "txd": [
    { "name": "loading_screen_spinner", "mode": "replace",
      "textures": [ { "name": "loading_screen_spinner_i1", "image": "src/spinner.png" } ] },
    { "name": "g6_example_icons", "mode": "add",
      "textures": [ { "name": "g6_example_badge", "image": "src/badge.png", "format": "BC7_UNORM" } ] }
  ]
}
```

| field | meaning |
|---|---|
| `name` (dictionary) | stem, `[a-z0-9_.-]`, up to 96; or `0x` + 16 hex digits (replace only) |
| `mode` | `replace` or `add` |
| `textures[].name` | texture name (ASCII); for replace it must exist in the game dictionary |
| `image` | `.png` (encoded by the builder) or `.dds` (blocks passed through: use it for BC6H, or for a better BC7 compressor) |
| `format` | add: DXGI name or number. PNG encoders: `R8G8B8A8_UNORM(_SRGB)`, `B8G8R8A8_UNORM(_SRGB)`, `R8_UNORM`, `A8_UNORM`, `R8G8_UNORM`, `BC1`, `BC3`, `BC4`, `BC5`, `BC7` (mode 6). Replace: taken from the game, may be given only if equal |
| `mips` | add: 0 = full chain. Replace: from the game |
| `resize` | replace, PNG: scale the image to the game texture's size (bilinear) |

Build (Go, `tools/phase3/rsc8go`):

```
go build -o rsc8go.exe ./cmd/rsc8go          (in tools\phase3\rsc8go)
rsc8go.exe txdbuild --manifest my_mod\assets\assets.json --dump <your dump folder>
python -m gta6mod assets check my_mod         (in sdk\python)
python -m gta6mod assets ls my_mod\assets\replace\txd\loading_screen_spinner.#td
```

`--dump` is needed for `replace` only: the builder reads the game texture's descriptor (format, size, mips, swizzle,
two flag fields) from your own dump by the dictionary's name64. It never copies game pixels; a built package holds only
your images.

Example: `sdk/examples/custom_assets` (`build.cmd`, with `G6_DUMP` set).

## Runtime settings (`gta6mod_runtime.ini`)

```
[assets]
replace=0      ; 1: texture replacements
add_new=0      ; 1: new dictionaries (needs [vfs] path_map)
root=          ; folder holding replace\ and add\; empty: <mods folder>\assets
```

Folders read, in order (an earlier folder wins a texture): `root`, then the `assets` component of every enabled
package in `packages\` (folder-name order).

Log lines to look for: `assets: engine checks passed`, `'...' -> TxdStore name64 0x...: N replacement texture(s)`,
`'<file>' (name64 ..., slot 0x...): N texture(s) replaced` (once per dictionary), and for add-new
`'<path>' registered: name64 ..., streaming index ...`.

## Script programs

The game keeps its script programs in the ScriptStore, keyed by `name32` = joaat of the lower-case name (the archive's
name column; `python -m gta6mod assets name32 <name>` prints it). The archives are signed, so the runtime serves a
mod's program at the store's Load, in the game's own buffers.

| | replace a game program | add a new program |
|---|---|---|
| file | `assets/replace/script/<name>.#script` | `assets/add/script/<name>.#script` |
| built by | `g6script fit` from a modified program payload, or `fit --hash` for the game's own program unchanged | `g6script new` from a listing you write |
| rule | fits the game program's pages exactly (same page count, same first page, nothing larger; the shipped programs are padded, so some growth fits); links only programs the game program links | links no other program (a loose registration has no dependency list) |
| runtime | `[assets] scripts=1`: when the game loads that program, its pages are replaced in the game's buffers, then the game places it as usual. Every program load is written to the log either way (request log) | `[assets] scripts_add=1`: registered through the game's loose-file path under `name32(<name>)`; needs `[vfs] path_map` (G-008) |
| when it runs | the next time the game loads that program (not while it stays resident) | after the script request native (`0xC1D326E309B1F532`) loaded it: `START_NEW_SCRIPT_WITH_NAME_HASH(name32, 0, entry hash)` returns 0 for a program that is not resident |

Both need `[runtime] mode=full` and the single-player guard. A replacement that does not fit is left out and logged
(`archive: replacement '...' not used: <why>`); the game's program loads.

`assets.json` gets a `scripts` part (it can sit next to `txd`; `rsc8go txdbuild` ignores it):

```json
{
  "format": 1,
  "scripts": [
    { "name": "g6_example_hello", "mode": "add", "listing": "scripts/g6_example_hello.g6s", "entry_args": 0 },
    { "name": "gym", "mode": "replace", "original": true },
    { "name": "0x08d17348", "mode": "replace", "payload": "D:/work/shared_modified.bin" }
  ]
}
```

| field | meaning |
|---|---|
| `name` | program name `[a-z0-9_-]` (1..96, no `.`: the game cuts a loose file's name at the last one); replace also `0x` + 8 hex digits (its name32) |
| `mode` | `add` or `replace` |
| `listing` (add) | a `g6script` listing (path inside the assets folder). `{NATIVE_NAME}` is replaced by that native's handler RVA from `sdk/data/generated/natives.index.json` (only natives marked observed). One function at offset 0 is the entry |
| `entry_args` (add) | the entry's argument count, 0..15 (default 0: started without an argument block). `ENTER`'s operand is `args << 4 \| locals` |
| `entry_hash` (add) | the entry's hash, `"0x..."` (default `0x0`): the third argument of `START_NEW_SCRIPT_WITH_NAME_HASH` |
| `template` (add, optional) | a program payload whose header constants the new program takes; default: the smallest story program of your dump |
| `payload` (replace) | a modified program payload (`g6script extract` + `g6script asm --base`); it is your own file from your dump, keep it out of a shared package |
| `original` (replace) | `true`: serve the game's own program unchanged (the first live check of G-141) |

Build (Rust, `tools/decomp-rs`; the codec keys and the template come from your dump, nothing is stored in the SDK):

```
cargo build --release --bin g6script                                   (in tools\decomp-rs)
python -m gta6mod assets scripts my_mod --dump <your dump folder>      (in sdk\python)
python -m gta6mod assets check my_mod
python -m gta6mod assets ls my_mod\assets\add\script\g6_example_hello.#script
```

The same steps by hand: `g6script new LISTING --name NAME --dump D --out F.#script`, `g6script fit PAYLOAD --dump D
--out F.#script` (or `--like ORIGINAL`), `g6script fit --hash H --dump D --out F.#script`, `g6script check F.#script
[--like ORIGINAL]`. `g6script` refuses to write these files inside this repository unless git ignores the path.

Example: `sdk/examples/custom_script` (`build.cmd`, with `G6_DUMP` set): adds `g6_example_hello` (asks the game for
its own name hash and ends) and serves `gym` unchanged.

Runtime settings:

```
[assets]
scripts=0       ; 1: ScriptStore Load hook: request log + replace\script
scripts_add=0   ; 1: register add\script (needs [vfs] path_map)
```

Log lines: `assets: script engine checks passed (ScriptStore Load rva 0x2994aa0, store rva 0x9dd7bc8, ...)`,
`'...gym.#script' -> ScriptStore name32 0x...: N bytes, ...`, `assets: scripts: active: ...`, then one line per
program load: `request N: ScriptStore Load name32 0x..., slot 0x..., 1 chunk(s), N bytes, thread T: archive` (or
`REPLACED by '...'`, or `archive: replacement '...' not used: <why>`). For add: `'<game path>' registered: name32
0x..., slot 0x..., streaming index 0x...`.

## Limits

- Programs: a replacement larger than the game program's pages, or one that links a new program, is not served (it
  would need memory or dependencies the game did not prepare). Whether the game checks anything in a modified program
  after load (`+0x114`, the per-native tables) is not known yet (G-137, G-141 checks 3 and 6).
- Same-surface replacement only. A bigger or differently formatted texture needs the game to allocate other memory;
  that is not built.
- Textures and script programs only. Drawables, PSO data and streamed `.ttpf` textures are listed in findings 27 §6
  with what blocks them.
- Python and Luau mods use packages like any other mod: the asset overlay is driven by the package, there is no
  script API for it.
