//! Every fact about the host program (LarpCity) and the runtime's file layout that this tool relies on,
//! each with where it was read. None of these is game data; a host update can change any of them.

use std::path::{Path, PathBuf};

/// Process name of the host. Package layout of LarpCity v1.2.4: `Larp\bin\larp.exe`.
pub const HOST_EXE: &str = "larp.exe";
/// The host maps the game as `larp-image-<16 hex>.dll` (dexnom-larp `crates/larp-loader/src/prepare.rs:30`).
/// Passed to g6inject as `--image-prefix`.
pub const HOST_IMAGE_PREFIX: &str = "larp-image-";
/// Start scripts in the package root (`series-x.cmd`, `series-s.cmd`); both run `bin\launch.ps1`.
pub const LAUNCH_SERIES_X: &str = "series-x.cmd";
pub const LAUNCH_SERIES_S: &str = "series-s.cmd";

/// Runtime files (sdk/runtime/loader/README.md "Files").
pub const RUNTIME_DLL: &str = "gta6mod_runtime.dll";
pub const RUNTIME_INI: &str = "gta6mod_runtime.ini";
pub const RUNTIME_LOG: &str = "gta6mod_runtime.log";
pub const UI_DLL: &str = "g6ui.dll";
pub const INJECTOR_EXE: &str = "g6inject.exe";
/// `[python] mods_dir` default (sdk/python/host/g6_python.ini); relative to the plugins folder.
pub const PYTHON_INI: &str = "g6_python.ini";
pub const PYTHON_MODS_DEFAULT: &str = "mods\\python";

/// Where everything lives for one LarpCity folder and one runtime folder.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Layout {
    pub larp_dir: PathBuf,
    pub runtime_dir: PathBuf,
}

impl Layout {
    /// The folders LarpCity loads every `.dll` and `.asi` from, in its search order
    /// (dexnom-larp `apps/larp/src/mods.rs` `load_mods`), each with a short label.
    pub fn native_mod_dirs(&self) -> Vec<(PathBuf, &'static str)> {
        let mut dirs = vec![(self.larp_dir.join("mods"), "Larp\\mods"), (self.larp_dir.join("bin").join("mods"), "Larp\\bin\\mods")];
        if let Some(local) = std::env::var_os("LOCALAPPDATA") {
            dirs.push((PathBuf::from(local).join("larp").join("mods"), "%LOCALAPPDATA%\\larp\\mods"));
        }
        dirs
    }
    /// Where a new native mod is copied to.
    pub fn native_install_dir(&self) -> PathBuf {
        self.larp_dir.join("mods")
    }
    /// The runtime loads `plugins\*.dll` next to itself (runtime.cpp `load_plugins`).
    pub fn plugins_dir(&self) -> PathBuf {
        self.runtime_dir.join("plugins")
    }
    /// Mod packages live in `<runtime folder>\packages\<id>` (sdk/docs/mod_package.md, section 1).
    pub fn packages_dir(&self) -> PathBuf {
        self.runtime_dir.join("packages")
    }
    /// The plugin DLL of a language host (`luau`, `python`), as named in the standard's component table.
    pub fn host_plugin(&self, host: &str) -> PathBuf {
        self.plugins_dir().join(format!("g6_{host}.dll"))
    }
    pub fn runtime_dll(&self) -> PathBuf {
        self.runtime_dir.join(RUNTIME_DLL)
    }
    pub fn runtime_ini(&self) -> PathBuf {
        self.runtime_dir.join(RUNTIME_INI)
    }
    pub fn runtime_log(&self) -> PathBuf {
        self.runtime_dir.join(RUNTIME_LOG)
    }
    pub fn python_ini(&self) -> PathBuf {
        self.plugins_dir().join(PYTHON_INI)
    }
    /// `mods_dir` is the `[python] mods_dir` value; relative values are relative to the plugins folder.
    pub fn python_mods_dir(&self, mods_dir: &str) -> PathBuf {
        let p = Path::new(mods_dir);
        if p.is_absolute() { p.to_path_buf() } else { self.plugins_dir().join(p) }
    }
    /// The Luau host loads `mods/luau/*/init.luau` relative to the process's working directory
    /// (sdk/luau/host/g6_luau_plugin.cpp); `bin\launch.ps1` sets that to the package root.
    /// Not covered: a `G6_LUAU_MODS` environment override.
    pub fn luau_mods_dir(&self) -> PathBuf {
        self.larp_dir.join("mods").join("luau")
    }
    pub fn launch_script(&self, series_s: bool) -> PathBuf {
        self.larp_dir.join(if series_s { LAUNCH_SERIES_S } else { LAUNCH_SERIES_X })
    }
    /// True when LarpCity itself loads the runtime at start (the runtime DLL sits in one of its mods folders).
    pub fn runtime_in_host_mods(&self) -> bool {
        self.native_mod_dirs().iter().any(|(d, _)| same_path(d, &self.runtime_dir))
    }
}

/// Case-insensitive comparison of two paths after trimming trailing separators. No file-system access.
pub fn same_path(a: &Path, b: &Path) -> bool {
    let norm = |p: &Path| p.to_string_lossy().replace('/', "\\").trim_end_matches('\\').to_lowercase();
    norm(a) == norm(b)
}

/// The package folder for what the user picked: picking the `bin` folder that holds `larp.exe` (an easy mistake,
/// the program is in there) gives its parent. Anything else is returned unchanged.
pub fn normalize_larp_dir(picked: &Path) -> PathBuf {
    let is_bin = picked.file_name().is_some_and(|n| n.eq_ignore_ascii_case("bin"));
    match picked.parent() {
        Some(parent) if is_bin && picked.join(HOST_EXE).is_file() && !picked.join("bin").join(HOST_EXE).is_file() => parent.to_path_buf(),
        _ => picked.to_path_buf(),
    }
}

/// Why `dir` is not a LarpCity package folder, or `Ok`.
pub fn check_larp_dir(dir: &Path) -> Result<(), String> {
    if dir.as_os_str().is_empty() {
        return Err("no folder chosen".into());
    }
    if !dir.is_dir() {
        return Err(format!("{} is not a folder", dir.display()));
    }
    let exe = dir.join("bin").join(HOST_EXE);
    if !exe.is_file() {
        return Err(format!("no bin\\{HOST_EXE} in {}", dir.display()));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn picking_the_bin_folder_gives_the_package_folder() {
        let root = std::env::temp_dir().join(format!("g6loader-host-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let larp = root.join("Larp");
        std::fs::create_dir_all(larp.join("bin")).unwrap();
        std::fs::write(larp.join("bin").join(HOST_EXE), b"x").unwrap();
        assert_eq!(normalize_larp_dir(&larp.join("bin")), larp);
        assert_eq!(normalize_larp_dir(&larp), larp);
        assert_eq!(normalize_larp_dir(&root.join("other").join("bin")), root.join("other").join("bin"));
        assert!(check_larp_dir(&normalize_larp_dir(&larp.join("bin"))).is_ok());
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn same_path_ignores_case_slashes_and_trailing_separator() {
        assert!(same_path(Path::new(r"C:\Larp\mods\"), Path::new("c:/larp/MODS")));
        assert!(!same_path(Path::new(r"C:\Larp\mods"), Path::new(r"C:\Larp\mods2")));
    }

    #[test]
    fn runtime_in_host_mods_only_for_the_hosts_folders() {
        let larp = PathBuf::from(r"C:\Larp");
        assert!(Layout { larp_dir: larp.clone(), runtime_dir: larp.join("mods") }.runtime_in_host_mods());
        assert!(!Layout { larp_dir: larp.clone(), runtime_dir: larp.join("gta6mod") }.runtime_in_host_mods());
    }

    #[test]
    fn python_mods_dir_resolves_against_plugins() {
        let l = Layout { larp_dir: r"C:\Larp".into(), runtime_dir: r"C:\Larp\mods".into() };
        assert_eq!(l.python_mods_dir(r"mods\python"), PathBuf::from(r"C:\Larp\mods\plugins\mods\python"));
        assert_eq!(l.python_mods_dir(r"D:\py"), PathBuf::from(r"D:\py"));
    }
}
