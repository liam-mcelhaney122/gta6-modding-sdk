//! The tool's own settings, kept in `%APPDATA%\g6loader\g6loader.ini`.

use std::path::{Path, PathBuf};

use crate::host::Layout;
use crate::ini;
use crate::theme::ThemeId;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LoadMethod {
    /// The runtime sits in a LarpCity mods folder and LarpCity loads it at start.
    HostMods,
    /// The runtime sits anywhere; g6inject loads it into the running game.
    Inject,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Config {
    pub larp_dir: PathBuf,
    /// Empty = `<larp_dir>\mods`.
    pub runtime_dir: PathBuf,
    /// Build output folder the runtime is installed from (`sdk\runtime\loader\build`).
    pub source_dir: PathBuf,
    /// Empty = `g6inject.exe` in `source_dir`.
    pub injector: PathBuf,
    pub series_s: bool,
    pub load_method: LoadMethod,
    pub theme: ThemeId,
}

impl Default for Config {
    fn default() -> Self {
        Config {
            larp_dir: PathBuf::new(),
            runtime_dir: PathBuf::new(),
            source_dir: PathBuf::new(),
            injector: PathBuf::new(),
            series_s: false,
            load_method: LoadMethod::HostMods,
            theme: ThemeId::Sunset,
        }
    }
}

const SECTION: &str = "g6loader";

pub fn default_path() -> Option<PathBuf> {
    Some(PathBuf::from(std::env::var_os("APPDATA")?).join("g6loader").join("g6loader.ini"))
}

impl Config {
    pub fn load(file: &Path) -> Config {
        let get = |key: &str| ini::read(file, SECTION, key, "");
        Config {
            larp_dir: crate::host::normalize_larp_dir(Path::new(&get("larp_dir"))),
            runtime_dir: get("runtime_dir").into(),
            source_dir: get("source_dir").into(),
            injector: get("injector").into(),
            series_s: get("console") == "series-s",
            load_method: if get("load_method") == "inject" { LoadMethod::Inject } else { LoadMethod::HostMods },
            theme: ThemeId::from_config(&get("theme")),
        }
    }

    pub fn save(&self, file: &Path) -> std::io::Result<()> {
        if let Some(dir) = file.parent() {
            std::fs::create_dir_all(dir)?;
        }
        // The profile API stores text in the ANSI code page unless the file is UTF-16; start a new file with a
        // UTF-16 byte-order mark so any folder name survives.
        if !file.exists() {
            std::fs::write(file, [0xFF, 0xFE])?;
        }
        let path = |p: &Path| p.to_string_lossy().into_owned();
        let values = [
            ("larp_dir", path(&self.larp_dir)),
            ("runtime_dir", path(&self.runtime_dir)),
            ("source_dir", path(&self.source_dir)),
            ("injector", path(&self.injector)),
            ("console", if self.series_s { "series-s" } else { "series-x" }.to_owned()),
            ("load_method", if self.load_method == LoadMethod::Inject { "inject" } else { "host-mods" }.to_owned()),
            ("theme", self.theme.config_value().to_owned()),
        ];
        values.iter().try_for_each(|(k, v)| ini::write(file, SECTION, k, v))
    }

    /// The layout these settings describe, or `None` until a LarpCity folder is chosen.
    /// `HostMods`: the runtime folder is always `<larp_dir>\mods`. `Inject`: `runtime_dir`, or `<larp_dir>\gta6mod`
    /// when that is empty (a folder LarpCity does not load from).
    pub fn layout(&self) -> Option<Layout> {
        if self.larp_dir.as_os_str().is_empty() {
            return None;
        }
        let runtime_dir = match self.load_method {
            LoadMethod::HostMods => self.larp_dir.join("mods"),
            LoadMethod::Inject if self.runtime_dir.as_os_str().is_empty() => self.larp_dir.join("gta6mod"),
            LoadMethod::Inject => self.runtime_dir.clone(),
        };
        Some(Layout { larp_dir: self.larp_dir.clone(), runtime_dir })
    }

    pub fn injector_path(&self) -> PathBuf {
        if self.injector.as_os_str().is_empty() { self.source_dir.join(crate::host::INJECTOR_EXE) } else { self.injector.clone() }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn save_then_load_round_trips() {
        let dir = std::env::temp_dir().join(format!("g6loader-config-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let file = dir.join("sub").join("g6loader.ini");
        assert_eq!(Config::load(&file), Config::default());
        let cfg = Config {
            larp_dir: r"D:\Игры\Larp ゲーム".into(),
            runtime_dir: r"D:\rt".into(),
            source_dir: r"C:\sdk\runtime\loader\build".into(),
            injector: PathBuf::new(),
            series_s: true,
            load_method: LoadMethod::Inject,
            theme: ThemeId::Midnight,
        };
        cfg.save(&file).unwrap();
        assert_eq!(Config::load(&file), cfg);
        assert_eq!(cfg.injector_path(), PathBuf::from(r"C:\sdk\runtime\loader\build\g6inject.exe"));
        assert_eq!(cfg.layout().unwrap().runtime_dir, PathBuf::from(r"D:\rt"));
        assert_eq!(Config { runtime_dir: PathBuf::new(), ..cfg.clone() }.layout().unwrap().runtime_dir, PathBuf::from(r"D:\Игры\Larp ゲーム\gta6mod"));
        assert_eq!(Config { load_method: LoadMethod::HostMods, ..cfg }.layout().unwrap().runtime_dir, PathBuf::from(r"D:\Игры\Larp ゲーム\mods"));
        assert!(Config::default().layout().is_none());
    }
}
