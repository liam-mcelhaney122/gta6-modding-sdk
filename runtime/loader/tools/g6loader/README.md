# 8Ball (g6loader, desktop mod loader)

A Windows program with a window for the gta6mod runtime under LarpCity: it lists the mods on disk, switches them
on and off, adds new ones, edits the runtime's settings, installs the runtime files, starts the game and shows the
runtime's log. Written in Rust with egui/eframe 0.38.

It only moves and copies files, writes ini values and starts programs. It holds no game offsets and does not touch
the game's memory; loading into the game is done by LarpCity itself or by `g6inject.exe`.

**Status:** builds and its unit tests pass (`cargo test`, 38 tests). Since 2026-12-08 new mods are accepted only as
packages of the mod package standard, format 1 (`sdk/docs/mod_package.md`); see "Mod packages" below. The runtime
does not load packages yet, so a package installed here is checked and stored but does not run. Tried once with the game on 2026-12-08
(LarpCity v1.2.6-rc.2, `series-s.cmd`, load method Inject, runtime `mode=readonly`), every step done by clicking in
the window: *Install / update runtime* copied the three files; the Mode and guard switches rewrote the ini; *Play*
started the game; g6inject found `larp.exe` with `larp-image-b99f876b74d4a77f.dll` and loaded the runtime 2 s later
(`exit 0 (ok)`); the sidebar showed *Game running* and *Runtime loaded*; the runtime log ended with `identity: build
1.0.2.1 accepted (headers + imphash)` and `init finished: 0 (ok)`. Not tried with the game: the "LarpCity mods
folder" load method, `mode=observe`/`full`, plugins and script mods, the in-game menu.

## Build

```bat
cd sdk\runtime\loader\tools\g6loader
cargo test
cargo build --release
```
Output: `target\release\g6loader.exe` (one file, about 7 MB). Toolchain used: Rust 1.100.0, `x86_64-pc-windows-msvc`.
Dependencies (Cargo.toml): `eframe 0.38.0` (glow renderer, so OpenGL), `rfd 0.18.0` (file dialogs),
`windows-sys 0.101.0`, `serde_json 1.0.157`, `jsonschema 0.65.0` (no default features, so no network code),
`zip 9.9.0` (deflate only).

Options: `--config <absolute path>` uses another settings file instead of `%APPDATA%\g6loader\g6loader.ini`;
`--page mods|settings|log|larp|setup` picks the page shown at start.

## Pages

- **Mods.** The installed packages (name, version, id, authors, component types, description, a switch, and for
  each one the reasons it would not load), then the loose mod files found on disk. *Add mod* takes `.g6mod` files,
  *Add package folder* a folder with `mod.json`; dropping either on the window does the same. Anything else is
  refused. A warning box says why enabled mods would not run (runtime missing, mode not `full`, guard closed, host
  plugin missing).
- **Settings.** The keys of `gta6mod_runtime.ini` people change most (mode, guard attestation, log level, overlay,
  menu key, content overrides) and three keys of `g6_python.ini`. Written with the Win32 profile API, the same one
  the runtime reads with, so comments and other keys stay.
- **Log.** The end of `gta6mod_runtime.log` (last 768 KB), by level and search, and this program's own activity.
- **LarpCity.** The emulator's own settings files, in three tabs:
  - *Game and graphics*: `data\<id>\settings.ini` (what the F10 menu shows). Titles, descriptions and the allowed
    values are read from the comments LarpCity writes above each key, so nothing is hardcoded and a new LarpCity
    version brings its own list. Only keys already in the file can be changed, only to a listed value, and only
    that key's line is rewritten. Locked while the game runs (LarpCity writes the file itself then).
  - *Start options*: `options.ini` (`frame_rate` 30/40/60, `stream_budget` default or MB), limited to what
    `bin\launch.ps1` accepts.
  - *Keys and mouse*: every `key = value` line of `controls.ini` as a text box (free text: key names are not
    checked here), or a button that creates the file from `controls.example.ini`.
- **Setup.** The theme (Sunset: purple, pink and orange; Midnight: neutral dark), the LarpCity folder, which start script Play runs, how the runtime gets into the game, and installing
  the runtime files from a build folder.

## Mod packages (the only way to add a mod)

Code: `src/package.rs`. The two schemas in `sdk/schemas` are compiled into the program and applied unchanged.

- **Accepted:** `<id>-<version>.g6mod` (a zip with `mod.json` at its top), or a package folder. Installed to
  `<runtime folder>\packages\<id>\`.
- **Install:** unpack or copy into a work folder `packages\.staging-*`, run the checks, then rename into place. A
  failed check removes the work folder and changes nothing else. An installed version is replaced only after a
  question; `settings.user.json` and `.disabled` are carried over, every other old file goes.
- **Refused in a zip:** names with `..`, a leading slash, a drive letter or a backslash; links; `settings.user.json`
  or `.disabled`; more than 20 000 entries or 2 GB unpacked; a file name that is not `<id>-<version>.g6mod`.
- **Checks of the standard's section 5 done here:** 1 (schema, 64 KB), 2 (folder named after the id), 3 (component
  paths stay inside the folder, exist, right kind; a `plugin` is an x64 DLL exporting `g6_plugin_query` and
  `g6_plugin_load`), 4 (`settings.json`: schema, 256 KB, unique keys and groups, defaults pass their own limits,
  `group` and `visible_if` targets exist), 6 (hosts present as `plugins\g6_luau.dll` / `g6_python.dll`, required
  mods installed, on and in range, conflicts), 7 (load-order cycles).
- **Not done here:** check 5. The program has no trusted source for the running game build or the installed
  runtime's API version, so that check stays with the runtime.
- **Switching off:** an empty `.disabled` file in the package folder.
- **Not built yet:** the settings page made from `settings.json` and writing `settings.user.json` (both are listed
  for g6loader in section 7 of the standard). `package::value_error` already checks one value against one setting.

## Loose files: what is still listed, and how it is switched off

Loose files cannot be added any more. The ones already on disk (older installs, and the language host plugins,
which are loose by nature) are listed so they can be seen and switched off.

| kind | found in | loaded by | switched off by |
|---|---|---|---|
| Native (`.dll`, `.asi`) | `Larp\mods`, `Larp\bin\mods`, `%LOCALAPPDATA%\larp\mods` | LarpCity at start | `name.dll.disabled` |
| SDK plugin (`.dll`) | `<runtime folder>\plugins` | the runtime, `mode=full` | `name.dll.disabled` |
| Python (`.py`) | `[python] mods_dir` of `plugins\g6_python.ini` (default `plugins\mods\python`) | `g6_python.dll` | `name.py.disabled` |
| Luau (folder) | `Larp\mods\luau\<name>\init.luau` | `g6_luau.dll` | `init.luau.disabled` |

Each loader matches on the file extension, so a file with `.disabled` added is skipped. `gta6mod_runtime.dll` and
`g6ui.dll` are never listed as mods.

## Two ways to load the runtime (Setup page)

1. **LarpCity mods folder** (default). The runtime folder is `Larp\mods`. LarpCity loads every `.dll` there at its
   own start, so it loads `gta6mod_runtime.dll` like any mod; the runtime then finds `plugins\` beside itself.
   LarpCity also loads `g6ui.dll` from that folder directly; its `DllMain` only pins the module, the overlay starts
   only when the runtime calls it. *Not tried in the game yet.* Open point: LarpCity loads mods before the game
   image is mapped, and the runtime waits `wait_for_game_ms` (120 s by default) for it.
2. **Inject.** The runtime folder is any other folder (default `Larp\gta6mod`). After Play, g6loader runs
   `g6inject.exe --dll <runtime> --process larp.exe --image-prefix larp-image- --timeout-ms 300000`.
   This is how the runtime was loaded under VIctory; *worked with LarpCity v1.2.6-rc.2 on 2026-12-08 (mode=readonly; see Status).*

Host facts used, all in `src/host.rs` with their source: process name `larp.exe`, image module prefix `larp-image-`
(dexnom-larp `crates/larp-loader/src/prepare.rs:30`), start scripts `series-x.cmd` / `series-s.cmd`, LarpCity's
three mods folders (`apps/larp/src/mods.rs`), the Luau host's `mods/luau` relative to the working directory that
`bin\launch.ps1` sets to the package root.

## Not covered

- `LARP_NO_MODS=1`, `G6_LUAU_MODS` / `G6_LUAU_LIB` and other environment overrides are not read.
- UI content files (`.zmt`) are not listed; only the `content_overrides` switch is offered.
- Deleting a mod: use *Open folder* / *Show in folder*.
- Installing a language host (`g6_luau.dll`, `g6_python.dll` with its ini and Python home; see
  `sdk/docs/python_host.md`) is done by hand: hosts are not packages.

## Verify live (first session)

1. Setup: pick the LarpCity folder and the build folder, press *Install / update runtime*.
2. Press Play. Check that the game starts as it does from `series-x.cmd`.
3. Sidebar: *Game running (pid N)* appears, then *Runtime loaded* (the runtime DLL is in the game's module list).
4. Log page: the runtime's start lines appear (`identity: build 1.0.2.1 accepted`, `init finished: 0 (ok)`).
   With the mods-folder way, watch for `no module exporting __XMemAllocationHooks__ after ... ms`: that would mean
   the game image came later than `wait_for_game_ms`.
5. With Inject: the Loader activity list shows g6inject's lines and `confirmed: ... loaded in pid`.
