//! Copying the runtime's own files from a build folder into the runtime folder.

use std::fs;
use std::io;
use std::path::Path;

use crate::host;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileStatus {
    /// Not in the build folder (fine for optional files).
    NoSource,
    NotInstalled,
    UpToDate,
    Differs,
    /// A settings file that is already installed: the user's copy is never replaced.
    KeptUserCopy,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RuntimeFile {
    pub name: &'static str,
    pub required: bool,
    /// Copied only when missing in the runtime folder.
    pub user_settings: bool,
    pub what: &'static str,
}

pub const RUNTIME_FILES: [RuntimeFile; 3] = [
    RuntimeFile { name: host::RUNTIME_DLL, required: true, user_settings: false, what: "the runtime" },
    RuntimeFile { name: host::UI_DLL, required: false, user_settings: false, what: "in-game menu overlay" },
    RuntimeFile { name: host::RUNTIME_INI, required: false, user_settings: true, what: "runtime settings" },
];

fn same_content(a: &Path, b: &Path) -> io::Result<bool> {
    if fs::metadata(a)?.len() != fs::metadata(b)?.len() {
        return Ok(false);
    }
    Ok(fs::read(a)? == fs::read(b)?)
}

pub fn status(file: &RuntimeFile, source_dir: &Path, runtime_dir: &Path) -> FileStatus {
    let src = source_dir.join(file.name);
    let dst = runtime_dir.join(file.name);
    match (src.is_file(), dst.is_file()) {
        (_, true) if file.user_settings => FileStatus::KeptUserCopy,
        (false, _) => FileStatus::NoSource,
        (true, false) => FileStatus::NotInstalled,
        (true, true) => match same_content(&src, &dst) {
            Ok(true) => FileStatus::UpToDate,
            _ => FileStatus::Differs,
        },
    }
}

/// Copies what is missing or different. Each file is written beside its target and then renamed over it, so a
/// failure (for example the DLL is in use by a running game) leaves the installed file as it was. Returns one
/// line per file. On an error, files copied before it stay copied; the message names the file that failed.
pub fn install(source_dir: &Path, runtime_dir: &Path) -> Result<Vec<String>, String> {
    if host::same_path(source_dir, runtime_dir) {
        return Err("the build folder and the runtime folder are the same folder: nothing to copy".into());
    }
    for f in RUNTIME_FILES.iter().filter(|f| f.required) {
        if !source_dir.join(f.name).is_file() {
            return Err(format!("{} is missing in {}", f.name, source_dir.display()));
        }
    }
    fs::create_dir_all(runtime_dir.join("plugins")).map_err(|e| format!("{}: {e}", runtime_dir.display()))?;
    let mut done = Vec::new();
    for f in &RUNTIME_FILES {
        match status(f, source_dir, runtime_dir) {
            FileStatus::NoSource => done.push(format!("{}: not in the build folder, skipped", f.name)),
            FileStatus::UpToDate => done.push(format!("{}: already up to date", f.name)),
            FileStatus::KeptUserCopy => done.push(format!("{}: kept your copy", f.name)),
            FileStatus::NotInstalled | FileStatus::Differs => {
                let dst = runtime_dir.join(f.name);
                let tmp = runtime_dir.join(format!("{}.new", f.name));
                let step = fs::copy(source_dir.join(f.name), &tmp).and_then(|_| fs::rename(&tmp, &dst));
                if let Err(e) = step {
                    let _ = fs::remove_file(&tmp);
                    return Err(format!("{}: {e} (is the game running?)", f.name));
                }
                done.push(format!("{}: installed", f.name));
            }
        }
    }
    Ok(done)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dirs(name: &str) -> (std::path::PathBuf, std::path::PathBuf) {
        let root = std::env::temp_dir().join(format!("g6loader-deploy-{}-{name}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        let (src, dst) = (root.join("build"), root.join("runtime"));
        fs::create_dir_all(&src).unwrap();
        (src, dst)
    }

    #[test]
    fn install_copies_updates_and_keeps_the_users_ini() {
        let (src, dst) = dirs("flow");
        assert!(install(&src, &dst).unwrap_err().contains(host::RUNTIME_DLL));

        fs::write(src.join(host::RUNTIME_DLL), b"v1").unwrap();
        fs::write(src.join(host::RUNTIME_INI), b"[runtime]\nmode=readonly\n").unwrap();
        assert_eq!(status(&RUNTIME_FILES[0], &src, &dst), FileStatus::NotInstalled);
        assert_eq!(status(&RUNTIME_FILES[1], &src, &dst), FileStatus::NoSource);
        install(&src, &dst).unwrap();
        assert!(dst.join("plugins").is_dir());
        assert_eq!(status(&RUNTIME_FILES[0], &src, &dst), FileStatus::UpToDate);

        fs::write(dst.join(host::RUNTIME_INI), b"[runtime]\nmode=full\n").unwrap();
        fs::write(src.join(host::RUNTIME_DLL), b"v2").unwrap();
        assert_eq!(status(&RUNTIME_FILES[0], &src, &dst), FileStatus::Differs);
        assert_eq!(status(&RUNTIME_FILES[2], &src, &dst), FileStatus::KeptUserCopy);
        install(&src, &dst).unwrap();
        assert_eq!(fs::read(dst.join(host::RUNTIME_DLL)).unwrap(), b"v2");
        assert_eq!(fs::read(dst.join(host::RUNTIME_INI)).unwrap(), b"[runtime]\nmode=full\n");
        assert!(!dst.join(format!("{}.new", host::RUNTIME_DLL)).exists());

        assert!(install(&src, &src).is_err());
    }
}
