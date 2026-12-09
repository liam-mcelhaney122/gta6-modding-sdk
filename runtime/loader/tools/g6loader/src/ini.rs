//! Ini access through the Win32 profile API: the same reader the runtime uses (`GetPrivateProfileStringW` in
//! runtime.cpp), so this tool sees exactly the value the runtime will see. Writes keep comments and other keys.

use std::io;
use std::os::windows::ffi::OsStrExt;
use std::path::Path;

use windows_sys::Win32::System::WindowsProgramming::{GetPrivateProfileStringW, WritePrivateProfileStringW};

fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(Some(0)).collect()
}
fn wide_path(p: &Path) -> Vec<u16> {
    p.as_os_str().encode_wide().chain(Some(0)).collect()
}

/// The profile API resolves a relative file name against the Windows folder, so only absolute paths are accepted.
fn require_absolute(file: &Path) -> io::Result<()> {
    if file.is_absolute() { Ok(()) } else { Err(io::Error::new(io::ErrorKind::InvalidInput, "ini path must be absolute")) }
}

/// The value of `[section] key`, or `default` when the file, section or key is missing.
pub fn read(file: &Path, section: &str, key: &str, default: &str) -> String {
    if require_absolute(file).is_err() {
        return default.to_owned();
    }
    let mut buf = vec![0u16; 2048];
    // SAFETY: every pointer is a NUL-terminated buffer we own; `buf` is passed with its real length.
    let n = unsafe {
        GetPrivateProfileStringW(wide(section).as_ptr(), wide(key).as_ptr(), wide(default).as_ptr(), buf.as_mut_ptr(), buf.len() as u32, wide_path(file).as_ptr())
    };
    String::from_utf16_lossy(&buf[..(n as usize).min(buf.len())])
}

pub fn read_bool(file: &Path, section: &str, key: &str, default: bool) -> bool {
    // The runtime's switches are `GetPrivateProfileIntW(...) == 1`.
    read(file, section, key, if default { "1" } else { "0" }).trim() == "1"
}

/// Sets `[section] key=value`, creating the file, section or key as needed.
pub fn write(file: &Path, section: &str, key: &str, value: &str) -> io::Result<()> {
    require_absolute(file)?;
    if value.contains(['\r', '\n']) || key.contains(['\r', '\n', '=']) || section.contains(['\r', '\n', ']']) {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "ini section, key and value must be single-line"));
    }
    // SAFETY: NUL-terminated buffers we own.
    let ok = unsafe { WritePrivateProfileStringW(wide(section).as_ptr(), wide(key).as_ptr(), wide(value).as_ptr(), wide_path(file).as_ptr()) };
    if ok == 0 { Err(io::Error::last_os_error()) } else { Ok(()) }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp_file(name: &str) -> std::path::PathBuf {
        let dir = std::env::temp_dir().join(format!("g6loader-ini-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        dir.join("test.ini")
    }

    #[test]
    fn missing_file_gives_the_default() {
        let f = temp_file("missing");
        assert_eq!(read(&f, "runtime", "mode", "readonly"), "readonly");
        assert!(!read_bool(&f, "ui", "overlay", false));
    }

    #[test]
    fn write_keeps_comments_and_other_keys() {
        let f = temp_file("keep");
        std::fs::write(&f, "; header comment\r\n[runtime]\r\n; about mode\r\nmode=readonly\r\nidentity=normal\r\n\r\n[ui]\r\noverlay=0\r\n").unwrap();
        write(&f, "runtime", "mode", "full").unwrap();
        write(&f, "ui", "overlay", "1").unwrap();
        write(&f, "log", "level", "debug").unwrap();
        assert_eq!(read(&f, "runtime", "mode", "readonly"), "full");
        assert_eq!(read(&f, "runtime", "identity", ""), "normal");
        assert!(read_bool(&f, "ui", "overlay", false));
        assert_eq!(read(&f, "log", "level", "info"), "debug");
        let text = std::fs::read_to_string(&f).unwrap();
        assert!(text.contains("; header comment") && text.contains("; about mode"), "{text}");
    }

    #[test]
    fn relative_paths_and_multi_line_values_are_refused() {
        assert!(write(Path::new("relative.ini"), "a", "b", "c").is_err());
        let f = temp_file("multiline");
        assert!(write(&f, "a", "b", "c\nd=1").is_err());
    }
}
