//! Reading the end of `gta6mod_runtime.log` while the runtime may still be writing it.

use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::time::SystemTime;

const TAIL_BYTES: u64 = 768 << 10;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Level {
    Debug,
    Info,
    Warn,
    Error,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LogLine {
    pub level: Level,
    /// Seconds since the runtime started, as printed (for example "33.625"); empty if the line has no prefix.
    pub time: String,
    /// "source: message" (the thread id is dropped).
    pub text: String,
}

/// One line of the runtime's format (log.cpp): `"%8llu.%03llu %s [%5lu] %s: message"`, level one of
/// DEBUG/INFO/WARN/ERROR. A line that does not match is kept whole at Info level.
pub fn parse_line(line: &str) -> LogLine {
    let whole = || LogLine { level: Level::Info, time: String::new(), text: line.trim_end().to_owned() };
    let rest = line.trim_start();
    let Some((time, rest)) = rest.split_once(' ') else { return whole() };
    if time.is_empty() || !time.bytes().all(|b| b.is_ascii_digit() || b == b'.') {
        return whole();
    }
    let rest = rest.trim_start();
    let Some((level, rest)) = rest.split_once(' ') else { return whole() };
    let level = match level {
        "DEBUG" => Level::Debug,
        "INFO" => Level::Info,
        "WARN" => Level::Warn,
        "ERROR" => Level::Error,
        _ => return whole(),
    };
    let rest = rest.trim_start();
    let text = match rest.strip_prefix('[').and_then(|r| r.split_once(']')) {
        Some((_tid, after)) => after.trim_start(),
        None => rest,
    };
    LogLine { level, time: time.to_owned(), text: text.trim_end().to_owned() }
}

/// Re-reads the tail of one file when its size or modification time changed.
#[derive(Default)]
pub struct LogTail {
    path: PathBuf,
    seen: Option<(u64, Option<SystemTime>)>,
    pub lines: Vec<LogLine>,
    /// True when only the end of a larger file is shown.
    pub truncated: bool,
    pub error: Option<String>,
}

impl LogTail {
    /// Returns true when `lines` changed.
    pub fn refresh(&mut self, path: &Path) -> bool {
        if self.path != path {
            *self = LogTail { path: path.to_path_buf(), ..Default::default() };
        }
        let meta = match std::fs::metadata(path) {
            Ok(m) => m,
            Err(_) => {
                let changed = self.seen.is_some() || !self.lines.is_empty();
                self.seen = None;
                self.lines.clear();
                self.truncated = false;
                self.error = None;
                return changed;
            }
        };
        let stamp = (meta.len(), meta.modified().ok());
        if self.seen == Some(stamp) {
            return false;
        }
        match read_tail(path, meta.len()) {
            Ok((text, truncated)) => {
                // A truncated read starts in the middle of a line: drop that partial first line.
                let mut it = text.lines();
                if truncated {
                    it.next();
                }
                self.lines = it.filter(|l| !l.trim().is_empty()).map(parse_line).collect();
                self.truncated = truncated;
                self.error = None;
                self.seen = Some(stamp);
            }
            Err(e) => self.error = Some(e.to_string()),
        }
        true
    }
}

fn read_tail(path: &Path, len: u64) -> std::io::Result<(String, bool)> {
    let mut f = File::open(path)?;
    let start = len.saturating_sub(TAIL_BYTES);
    f.seek(SeekFrom::Start(start))?;
    let mut bytes = Vec::new();
    f.take(TAIL_BYTES + (64 << 10)).read_to_end(&mut bytes)?;
    Ok((String::from_utf8_lossy(&bytes).into_owned(), start > 0))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_the_runtime_format() {
        let l = parse_line("      33.625 INFO  [18512] runtime: init finished: 0 (ok)\r\n");
        assert_eq!(l, LogLine { level: Level::Info, time: "33.625".into(), text: "runtime: init finished: 0 (ok)".into() });
        assert_eq!(parse_line("       0.000 ERROR [    7] ui: hook failed").level, Level::Error);
        assert_eq!(parse_line("       1.500 WARN  [   12] guard: closed").text, "guard: closed");
        assert_eq!(parse_line("       1.500 DEBUG [   12] x: y").level, Level::Debug);
    }

    #[test]
    fn other_lines_are_kept_whole() {
        for raw in ["", "plain text", "12.5 NOTE [1] x", "abc INFO [1] x", "no-space"] {
            let l = parse_line(raw);
            assert_eq!((l.level, l.time.as_str(), l.text.as_str()), (Level::Info, "", raw));
        }
    }

    #[test]
    fn refresh_follows_the_file() {
        let dir = std::env::temp_dir().join(format!("g6loader-log-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("gta6mod_runtime.log");
        let mut tail = LogTail::default();
        assert!(!tail.refresh(&path));
        std::fs::write(&path, "       0.000 INFO  [1] runtime: a\r\n       0.100 WARN  [1] runtime: b\r\n").unwrap();
        assert!(tail.refresh(&path));
        assert_eq!(tail.lines.len(), 2);
        assert!(!tail.refresh(&path));
        std::fs::remove_file(&path).unwrap();
        assert!(tail.refresh(&path));
        assert!(tail.lines.is_empty());
    }
}
