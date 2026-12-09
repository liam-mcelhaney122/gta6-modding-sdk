//! Loose mod files on disk (not packages): finding them and switching them on and off. New mods are added only
//! as packages (package.rs); what is listed here is what older installs and the language hosts left in place.
//!
//! A mod is switched off by adding `.disabled` to the one file its loader looks for. Each loader matches on
//! the file extension (LarpCity: `.dll`/`.asi`; the runtime: `plugins\*.dll`; the Python host: `*.py`; the
//! Luau host: `<mod>\init.luau`), so a renamed file is skipped and nothing else has to know about it.

use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use crate::host::{self, Layout};

pub const DISABLED_SUFFIX: &str = ".disabled";

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum ModKind {
    /// A `.dll` or `.asi` LarpCity loads itself.
    Native,
    /// A gta6mod plugin DLL in the runtime's `plugins` folder.
    Plugin,
    Python,
    Luau,
}

impl ModKind {
    pub const ALL: [ModKind; 4] = [ModKind::Plugin, ModKind::Python, ModKind::Luau, ModKind::Native];
    pub fn heading(self) -> &'static str {
        match self {
            ModKind::Native => "Native mods",
            ModKind::Plugin => "SDK plugins",
            ModKind::Python => "Python mods",
            ModKind::Luau => "Luau mods",
        }
    }
    pub fn loaded_by(self) -> &'static str {
        match self {
            ModKind::Native => "Loaded by LarpCity at start",
            ModKind::Plugin => "Loaded by the runtime in mode=full",
            ModKind::Python => "Run by the Python host plugin (g6_python.dll)",
            ModKind::Luau => "Run by the Luau host plugin (g6_luau.dll)",
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ModEntry {
    pub kind: ModKind,
    /// Name shown to the user: the file name without `.disabled`, or the Luau mod's folder name.
    pub name: String,
    /// The file that carries the on/off state (for Luau: `init.luau` or `init.luau.disabled`).
    pub path: PathBuf,
    pub enabled: bool,
    pub size: u64,
    pub modified: Option<SystemTime>,
    /// Short label of the folder the mod sits in.
    pub location: String,
}

/// Splits a file name into (name without the disabled suffix, enabled).
fn split_disabled(file_name: &str) -> (&str, bool) {
    let n = file_name.len();
    let s = DISABLED_SUFFIX.len();
    if n > s && file_name.is_char_boundary(n - s) && file_name[n - s..].eq_ignore_ascii_case(DISABLED_SUFFIX) {
        (&file_name[..n - s], false)
    } else {
        (file_name, true)
    }
}

fn has_ext(name: &str, exts: &[&str]) -> bool {
    Path::new(name).extension().and_then(|e| e.to_str()).is_some_and(|e| exts.iter().any(|x| e.eq_ignore_ascii_case(x)))
}

fn is_runtime_file(name: &str) -> bool {
    name.eq_ignore_ascii_case(host::RUNTIME_DLL) || name.eq_ignore_ascii_case(host::UI_DLL)
}

/// Files directly in `dir` whose name (without the disabled suffix) has one of `exts`.
fn scan_files(dir: &Path, exts: &[&str], kind: ModKind, location: &str, keep: impl Fn(&str) -> bool, out: &mut Vec<ModEntry>) {
    let Ok(entries) = fs::read_dir(dir) else { return };
    for entry in entries.flatten() {
        let Ok(meta) = entry.metadata() else { continue };
        if !meta.is_file() {
            continue;
        }
        let file_name = entry.file_name().to_string_lossy().into_owned();
        let (name, enabled) = split_disabled(&file_name);
        if !has_ext(name, exts) || !keep(name) {
            continue;
        }
        out.push(ModEntry {
            kind,
            name: name.to_owned(),
            path: entry.path(),
            enabled,
            size: meta.len(),
            modified: meta.modified().ok(),
            location: location.to_owned(),
        });
    }
}

/// Every mod found for this layout, sorted by kind, then name. `python_mods_dir` is the resolved `[python] mods_dir`.
pub fn scan(layout: &Layout, python_mods_dir: &Path) -> Vec<ModEntry> {
    let mut out = Vec::new();
    for (dir, label) in layout.native_mod_dirs() {
        // The runtime's own DLLs are shown as the runtime, not as mods.
        scan_files(&dir, &["dll", "asi"], ModKind::Native, label, |n| !is_runtime_file(n), &mut out);
    }
    scan_files(&layout.plugins_dir(), &["dll"], ModKind::Plugin, "plugins", |_| true, &mut out);
    // The Python host skips files that start with '_' or '.' (gta6mod/runtime/host.py).
    scan_files(python_mods_dir, &["py"], ModKind::Python, "python mods", |n| !n.starts_with(['_', '.']), &mut out);

    if let Ok(entries) = fs::read_dir(layout.luau_mods_dir()) {
        for entry in entries.flatten() {
            if !entry.metadata().is_ok_and(|m| m.is_dir()) {
                continue;
            }
            let on = entry.path().join("init.luau");
            let off = entry.path().join(format!("init.luau{DISABLED_SUFFIX}"));
            // If both exist the Luau host runs init.luau, so the mod is on.
            let (path, enabled) = if on.is_file() {
                (on, true)
            } else if off.is_file() {
                (off, false)
            } else {
                continue;
            };
            let meta = fs::metadata(&path).ok();
            out.push(ModEntry {
                kind: ModKind::Luau,
                name: entry.file_name().to_string_lossy().into_owned(),
                path,
                enabled,
                size: meta.as_ref().map_or(0, |m| m.len()),
                modified: meta.and_then(|m| m.modified().ok()),
                location: "mods\\luau".to_owned(),
            });
        }
    }
    out.sort_by(|a, b| (a.kind, a.name.to_lowercase(), &a.location).cmp(&(b.kind, b.name.to_lowercase(), &b.location)));
    out
}

/// The path the entry's file has when switched on or off.
pub fn toggled_path(path: &Path, enable: bool) -> Option<PathBuf> {
    let file_name = path.file_name()?.to_str()?;
    let (base, _) = split_disabled(file_name);
    let new_name = if enable { base.to_owned() } else { format!("{base}{DISABLED_SUFFIX}") };
    Some(path.with_file_name(new_name))
}

/// Renames the mod's file on or off. Refuses to replace an existing file. Returns the new path.
pub fn set_enabled(entry: &ModEntry, enable: bool) -> io::Result<PathBuf> {
    let target = toggled_path(&entry.path, enable).ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "mod path has no usable file name"))?;
    if target == entry.path {
        return Ok(target);
    }
    if target.exists() {
        return Err(io::Error::new(io::ErrorKind::AlreadyExists, format!("{} already exists", target.display())));
    }
    fs::rename(&entry.path, &target)?;
    Ok(target)
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Fixture {
        root: PathBuf,
        layout: Layout,
        py: PathBuf,
    }

    fn fixture(name: &str) -> Fixture {
        let root = std::env::temp_dir().join(format!("g6loader-mods-{}-{name}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        let larp = root.join("Larp");
        fs::create_dir_all(larp.join("bin")).unwrap();
        let layout = Layout { larp_dir: larp.clone(), runtime_dir: larp.join("mods") };
        let py = layout.python_mods_dir(host::PYTHON_MODS_DEFAULT);
        Fixture { root, layout, py }
    }

    fn touch(path: &Path, bytes: &[u8]) {
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, bytes).unwrap();
    }

    #[test]
    fn split_disabled_handles_case_and_short_names() {
        assert_eq!(split_disabled("a.dll"), ("a.dll", true));
        assert_eq!(split_disabled("a.dll.disabled"), ("a.dll", false));
        assert_eq!(split_disabled("a.dll.DISABLED"), ("a.dll", false));
        assert_eq!(split_disabled(".disabled"), (".disabled", true));
    }

    #[test]
    fn scan_finds_each_kind_and_skips_the_runtime_and_private_python_files() {
        let f = fixture("scan");
        let mods = f.layout.larp_dir.join("mods");
        touch(&mods.join("Trainer.asi"), b"x");
        touch(&mods.join("helper.dll.disabled"), b"xy");
        touch(&mods.join(host::RUNTIME_DLL), b"runtime");
        touch(&mods.join(host::UI_DLL), b"ui");
        touch(&mods.join("readme.txt"), b"no");
        touch(&mods.join("plugins").join("g6trainer.dll"), b"p");
        touch(&f.py.join("god_mode.py"), b"p");
        touch(&f.py.join("_private.py"), b"p");
        touch(&f.py.join("old.py.disabled"), b"p");
        touch(&mods.join("luau").join("spawn_car").join("init.luau"), b"l");
        touch(&mods.join("luau").join("off_mod").join("init.luau.disabled"), b"l");
        touch(&mods.join("luau").join("_lib").join("util.luau"), b"l");

        // The layout also lists the real %LOCALAPPDATA%\larp\mods; keep the test to its own folder.
        let found: Vec<ModEntry> = scan(&f.layout, &f.py).into_iter().filter(|m| m.path.starts_with(&f.root)).collect();
        let view: Vec<(ModKind, &str, bool)> = found.iter().map(|m| (m.kind, m.name.as_str(), m.enabled)).collect();
        assert_eq!(
            view,
            [
                (ModKind::Native, "helper.dll", false),
                (ModKind::Native, "Trainer.asi", true),
                (ModKind::Plugin, "g6trainer.dll", true),
                (ModKind::Python, "god_mode.py", true),
                (ModKind::Python, "old.py", false),
                (ModKind::Luau, "off_mod", false),
                (ModKind::Luau, "spawn_car", true),
            ]
        );
        let _ = fs::remove_dir_all(&f.root);
    }

    #[test]
    fn set_enabled_renames_both_ways_and_never_overwrites() {
        let f = fixture("toggle");
        let dll = f.layout.plugins_dir().join("a.dll");
        touch(&dll, b"a");
        let entry = scan(&f.layout, &f.py).into_iter().find(|m| m.name == "a.dll").unwrap();
        let off = set_enabled(&entry, false).unwrap();
        assert_eq!(off, f.layout.plugins_dir().join("a.dll.disabled"));
        assert!(off.is_file() && !dll.exists());

        touch(&dll, b"other");
        let entry = scan(&f.layout, &f.py).into_iter().find(|m| !m.enabled).unwrap();
        let err = set_enabled(&entry, true).unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::AlreadyExists);
        assert_eq!(fs::read(&dll).unwrap(), b"other");
        assert!(off.is_file());

        let luau = f.layout.luau_mods_dir().join("m").join("init.luau");
        touch(&luau, b"l");
        let entry = scan(&f.layout, &f.py).into_iter().find(|m| m.kind == ModKind::Luau).unwrap();
        assert_eq!(set_enabled(&entry, false).unwrap(), luau.with_file_name("init.luau.disabled"));
        let _ = fs::remove_dir_all(&f.root);
    }
}
