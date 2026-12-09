//! LarpCity's own settings files: `options.ini`, `controls.ini` and `data\<id>\settings.ini`.
//!
//! All three are `key = value` lines with `;` comments (settings.ini also has `[sections]`). Nothing about a
//! setting is hardcoded here: its title, description and allowed values are read from the comment lines LarpCity
//! itself writes above each key in settings.ini ("; Title. Description" and "; Values: a, b, c. Takes effect ...").
//! A change rewrites only that key's line; every other line, comment and the line endings stay as they were.

use std::fs;
use std::io;
use std::path::{Path, PathBuf};

const MAX_FILE_BYTES: u64 = 4 << 20;
const MAX_RANGE_SPAN: i64 = 256;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Item {
    /// Section name without brackets; empty for a file without sections.
    pub section: String,
    pub key: String,
    pub value: String,
    line: usize,
    /// First sentence of the comment above the key; the key itself when there is no comment.
    pub title: String,
    pub description: String,
    /// Allowed values when the comment lists them ("Values: ..."); empty = free text.
    pub values: Vec<String>,
    /// The list ends in a placeholder such as "a folder's path": any text is allowed besides the listed values.
    pub free_text: bool,
    /// What the comment says after the value list ("Takes effect at once. LARP_X wins over it.").
    pub effect: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Section {
    pub name: String,
    /// The comment lines directly above the `[section]` line.
    pub description: String,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Doc {
    lines: Vec<String>,
    newline: String,
    trailing_newline: bool,
    pub sections: Vec<Section>,
    pub items: Vec<Item>,
}

/// `key = value` with the comment part cut off, or `None` for any other line.
fn entry(line: &str) -> Option<(&str, &str)> {
    let t = line.trim();
    if t.is_empty() || t.starts_with([';', '#', '[']) {
        return None;
    }
    let (key, value) = t.split_once('=')?;
    let key = key.trim();
    if key.is_empty() || !key.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') {
        return None;
    }
    Some((key, value.trim()))
}

fn comment_text(line: &str) -> Option<&str> {
    line.trim().strip_prefix(';').map(str::trim)
}

/// Splits "a, b, 0 to 4. Takes effect at once." into the value list and the rest. A "N to M" entry becomes every
/// whole number in it (when the span is small); a list that cannot be read gives no values (free text).
fn parse_values(text: &str) -> (Vec<String>, bool, String) {
    let (list, effect) = match text.find(". Takes effect") {
        Some(i) => (&text[..i], text[i + 2..].trim()),
        None => (text.trim_end_matches('.'), ""),
    };
    let mut values = Vec::new();
    let mut free_text = false;
    for part in list.split(',').map(str::trim).filter(|p| !p.is_empty()) {
        // "a folder's path" describes a value instead of naming one.
        if part.starts_with("a ") || part.starts_with("an ") {
            free_text = true;
            continue;
        }
        // "default (off)": the value with a note about what it means.
        let part = match part.split_once(" (") {
            Some((value, note)) if note.ends_with(')') => value.trim(),
            _ => part,
        };
        match part.split_once(" to ").map(|(a, b)| (a.trim().parse::<i64>(), b.trim().parse::<i64>())) {
            Some((Ok(lo), Ok(hi))) if lo <= hi && hi - lo <= MAX_RANGE_SPAN => values.extend((lo..=hi).map(|n| n.to_string())),
            Some((Ok(_), Ok(_))) => return (Vec::new(), true, effect.to_owned()),
            _ => values.push(part.to_owned()),
        }
    }
    (values, free_text, effect.to_owned())
}

impl Doc {
    pub fn parse(text: &str) -> Doc {
        let text = text.strip_prefix('\u{feff}').unwrap_or(text);
        let newline = if text.contains("\r\n") { "\r\n" } else { "\n" };
        let lines: Vec<String> = text.lines().map(str::to_owned).collect();
        let mut doc = Doc { newline: newline.to_owned(), trailing_newline: text.ends_with('\n'), ..Default::default() };
        let mut section = String::new();
        // Comment lines since the last blank line or entry: the documentation of whatever comes next.
        let mut pending: Vec<&str> = Vec::new();
        for (n, line) in lines.iter().enumerate() {
            let t = line.trim();
            if let Some(c) = comment_text(line) {
                pending.push(c);
            } else if t.starts_with('[') && t.ends_with(']') {
                section = t[1..t.len() - 1].trim().to_owned();
                doc.sections.push(Section { name: section.clone(), description: pending.join(" ") });
                pending.clear();
            } else if let Some((key, value)) = entry(line) {
                let mut item = Item {
                    section: section.clone(),
                    key: key.to_owned(),
                    value: value.to_owned(),
                    line: n,
                    title: key.to_owned(),
                    description: String::new(),
                    values: Vec::new(),
                    free_text: false,
                    effect: String::new(),
                };
                let mut prose = Vec::new();
                for c in pending.drain(..) {
                    match c.strip_prefix("Values:") {
                        Some(list) => (item.values, item.free_text, item.effect) = parse_values(list.trim()),
                        None => prose.push(c),
                    }
                }
                // Only a comment that carries a value list is known to be "Title. Description".
                if !item.values.is_empty() || !item.effect.is_empty() {
                    let all = prose.join(" ");
                    match all.split_once(". ") {
                        Some((title, rest)) => (item.title, item.description) = (title.to_owned(), rest.to_owned()),
                        None if !all.is_empty() => item.title = all.trim_end_matches('.').to_owned(),
                        None => {}
                    }
                }
                doc.items.push(item);
            } else {
                pending.clear();
            }
        }
        doc.lines = lines;
        doc
    }

    pub fn load(path: &Path) -> io::Result<Doc> {
        let len = fs::metadata(path)?.len();
        if len > MAX_FILE_BYTES {
            return Err(io::Error::other(format!("{len} bytes is too large for a settings file")));
        }
        Ok(Doc::parse(&String::from_utf8_lossy(&fs::read(path)?)))
    }

    pub fn get(&self, section: &str, key: &str) -> Option<&Item> {
        self.items.iter().find(|i| i.section == section && i.key == key)
    }

    /// Rewrites the key's line as `key = value`. Returns false when the key is not in the file.
    pub fn set(&mut self, section: &str, key: &str, value: &str) -> bool {
        let Some(item) = self.items.iter_mut().find(|i| i.section == section && i.key == key) else { return false };
        item.value = value.to_owned();
        self.lines[item.line] = format!("{key} = {value}");
        true
    }

    pub fn to_text(&self) -> String {
        let mut text = self.lines.join(&self.newline);
        if self.trailing_newline {
            text.push_str(&self.newline);
        }
        text
    }
}

fn check_value(value: &str) -> io::Result<()> {
    if value.contains(['\r', '\n', ';']) {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "a value must be one line without ';'"));
    }
    Ok(())
}

/// Changes one key in the file on disk: reads the file again (so a change made elsewhere since is kept), sets the
/// key, writes a new file beside it and renames it over the old one. When the item lists its allowed values, any
/// other value is refused. A key that is not in the file is an error; nothing is added.
pub fn set_in_file(path: &Path, section: &str, key: &str, value: &str) -> io::Result<()> {
    check_value(value)?;
    let mut doc = Doc::load(path)?;
    let item = doc.get(section, key).ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, format!("no key '{key}' in {}", path.display())))?;
    if !item.values.is_empty() && !item.free_text && !item.values.iter().any(|v| v == value) {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, format!("'{value}' is not one of the values listed for {key}")));
    }
    doc.set(section, key, value);
    let tmp = path.with_extension("ini.g6tmp");
    let step = fs::write(&tmp, doc.to_text()).and_then(|_| fs::rename(&tmp, path));
    if step.is_err() {
        let _ = fs::remove_file(&tmp);
    }
    step
}

// ------------------------------------------------------------------ where the files are

/// `options.ini` in the package root: read by `bin\launch.ps1` at each launch.
pub fn options_path(larp_dir: &Path) -> PathBuf {
    larp_dir.join("options.ini")
}
/// `controls.ini` in the package root (controls.example.ini: "Copy this file into your main Larp\ folder").
pub fn controls_path(larp_dir: &Path) -> PathBuf {
    larp_dir.join("controls.ini")
}
pub fn controls_example_path(larp_dir: &Path) -> PathBuf {
    larp_dir.join("controls.example.ini")
}

/// Every `data\<id>\settings.ini` (launch.ps1 sets the data folder to `<package>\data`; LarpCity keeps one
/// subfolder per title). Sorted by path.
pub fn settings_paths(larp_dir: &Path) -> Vec<PathBuf> {
    let mut found: Vec<PathBuf> = fs::read_dir(larp_dir.join("data"))
        .into_iter()
        .flatten()
        .flatten()
        .map(|e| e.path().join("settings.ini"))
        .filter(|p| p.is_file())
        .collect();
    found.sort();
    found
}

/// The two keys `bin\launch.ps1` accepts in options.ini, with the values it accepts (it stops on anything else).
pub const FRAME_RATES: [&str; 3] = ["30", "40", "60"];
pub const FRAME_RATE_DEFAULT: &str = "60";
pub const STREAM_BUDGET_DEFAULT: &str = "default";

/// launch.ps1: `stream_budget` matches `^(default|[1-9][0-9]{0,6})$`.
pub fn valid_stream_budget(value: &str) -> bool {
    value == STREAM_BUDGET_DEFAULT || (!value.is_empty() && value.len() <= 7 && !value.starts_with('0') && value.bytes().all(|b| b.is_ascii_digit()))
}

/// Sets a key of options.ini, adding the line when the file has no such key (launch.ps1 uses its default then).
pub fn set_option(larp_dir: &Path, key: &str, value: &str) -> io::Result<()> {
    let ok = match key {
        "frame_rate" => FRAME_RATES.contains(&value),
        "stream_budget" => valid_stream_budget(value),
        _ => false,
    };
    if !ok {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, format!("options.ini: '{key} = {value}' is not accepted by launch.ps1")));
    }
    let path = options_path(larp_dir);
    if !path.is_file() {
        return fs::write(&path, format!("{key} = {value}\r\n"));
    }
    if Doc::load(&path)?.get("", key).is_none() {
        let mut text = String::from_utf8_lossy(&fs::read(&path)?).into_owned();
        if !text.is_empty() && !text.ends_with('\n') {
            text.push_str("\r\n");
        }
        text.push_str(&format!("{key} = {value}\r\n"));
        return fs::write(&path, text);
    }
    set_in_file(&path, "", key, value)
}

#[cfg(test)]
mod tests {
    use super::*;

    const SAMPLE: &str = "; File header.\r\n; More header.\r\n\r\n; Settings read in the title's code.\r\n[picture]\r\n\r\n; Language. Display language for the menu. Takes effect immediately.\r\n; Values: default, en, zh-CN, pt-BR. Takes effect at once. LARP_LANGUAGE wins over it.\r\nlanguage = default\r\n\r\n; Sharpness. How sharp.\r\n; Values: default, 0 to 4. Takes effect at once.\r\nsharp = 2\r\n\r\n[layer]\r\n; Exposure. Brightness.\r\n; Values: default, -1.0, +0.5, ultra quality. Takes effect at the next start (made once, at start).\r\nexposure = +0.5\r\n";

    #[test]
    fn reads_titles_values_ranges_and_sections_from_the_comments() {
        let doc = Doc::parse(SAMPLE);
        assert_eq!(doc.sections, [
            Section { name: "picture".into(), description: "Settings read in the title's code.".into() },
            Section { name: "layer".into(), description: String::new() },
        ]);
        let lang = doc.get("picture", "language").unwrap();
        assert_eq!((lang.title.as_str(), lang.value.as_str()), ("Language", "default"));
        assert_eq!(lang.description, "Display language for the menu. Takes effect immediately.");
        assert_eq!(lang.values, ["default", "en", "zh-CN", "pt-BR"]);
        assert_eq!(lang.effect, "Takes effect at once. LARP_LANGUAGE wins over it.");
        assert_eq!(doc.get("picture", "sharp").unwrap().values, ["default", "0", "1", "2", "3", "4"]);
        let exp = doc.get("layer", "exposure").unwrap();
        assert_eq!(exp.values, ["default", "-1.0", "+0.5", "ultra quality"]);
        assert_eq!(exp.effect, "Takes effect at the next start (made once, at start).");
        assert!(doc.get("picture", "exposure").is_none());
        assert_eq!(parse_values("default (off), off, on. Takes effect at the next start. X wins."), (vec!["default".to_owned(), "off".into(), "on".into()], false, "Takes effect at the next start. X wins.".to_owned()));
        assert_eq!(parse_values("default, a folder's path. Takes effect at the next start."), (vec!["default".to_owned()], true, "Takes effect at the next start.".to_owned()));
    }

    #[test]
    fn a_change_touches_one_line_only() {
        let mut doc = Doc::parse(SAMPLE);
        assert_eq!(doc.to_text(), SAMPLE);
        assert!(doc.set("picture", "language", "pt-BR"));
        assert!(!doc.set("picture", "nope", "1"));
        assert_eq!(doc.to_text(), SAMPLE.replace("language = default", "language = pt-BR"));
    }

    #[test]
    fn plain_files_without_value_lists_are_free_text() {
        let doc = Doc::parse("; Movement (Left Stick)\nmove_up = W, UP\n; walk_scale = 0.4\nsprint = SPACE ; note\n\nnot a setting\n");
        let view: Vec<(&str, &str, &str)> = doc.items.iter().map(|i| (i.key.as_str(), i.value.as_str(), i.title.as_str())).collect();
        assert_eq!(view, [("move_up", "W, UP", "move_up"), ("sprint", "SPACE ; note", "sprint")]);
        assert!(doc.items.iter().all(|i| i.values.is_empty()));
        assert_eq!(doc.to_text(), "; Movement (Left Stick)\nmove_up = W, UP\n; walk_scale = 0.4\nsprint = SPACE ; note\n\nnot a setting\n");
    }

    #[test]
    fn set_in_file_checks_the_listed_values() {
        let dir = std::env::temp_dir().join(format!("g6loader-larpcfg-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(dir.join("data").join("7952987A")).unwrap();
        let path = dir.join("data").join("7952987A").join("settings.ini");
        fs::write(&path, SAMPLE).unwrap();
        assert_eq!(settings_paths(&dir), [path.clone()]);

        set_in_file(&path, "picture", "sharp", "4").unwrap();
        assert!(set_in_file(&path, "picture", "sharp", "5").is_err());
        assert!(set_in_file(&path, "picture", "missing", "1").is_err());
        assert!(set_in_file(&path, "picture", "language", "en\nx = 1").is_err());
        assert_eq!(fs::read_to_string(&path).unwrap(), SAMPLE.replace("sharp = 2", "sharp = 4"));
        assert!(!path.with_extension("ini.g6tmp").exists());

        // options.ini: only what launch.ps1 accepts; a missing key is added, comments stay.
        fs::write(options_path(&dir), "; cap\r\nframe_rate = 60\r\n").unwrap();
        set_option(&dir, "frame_rate", "40").unwrap();
        set_option(&dir, "stream_budget", "2000").unwrap();
        assert!(set_option(&dir, "frame_rate", "120").is_err());
        assert!(set_option(&dir, "stream_budget", "0200").is_err());
        assert!(set_option(&dir, "hdr", "1").is_err());
        assert_eq!(fs::read_to_string(options_path(&dir)).unwrap(), "; cap\r\nframe_rate = 40\r\nstream_budget = 2000\r\n");
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn stream_budget_follows_the_launch_scripts_pattern() {
        for ok in ["default", "1", "2000", "9999999"] {
            assert!(valid_stream_budget(ok), "{ok}");
        }
        for bad in ["", "0", "012", "12345678", "2 000", "Default", "-5"] {
            assert!(!valid_stream_budget(bad), "{bad}");
        }
    }

    #[test]
    fn the_installed_settings_file_parses_fully_when_present() {
        // The real file LarpCity wrote, when G6_LARP_SETTINGS names one: every key must come with a value list
        // that holds its current value, and writing the file back must give the same bytes.
        let Some(real) = std::env::var_os("G6_LARP_SETTINGS").map(PathBuf::from) else {
            eprintln!("skipped: G6_LARP_SETTINGS not set");
            return;
        };
        let real = real.as_path();
        let doc = Doc::load(real).expect("read G6_LARP_SETTINGS");
        assert!(doc.items.len() > 50, "{} items", doc.items.len());
        for item in &doc.items {
            assert!(!item.values.is_empty(), "{} has no value list", item.key);
            assert!(item.free_text || item.values.iter().any(|v| *v == item.value), "{} = {} is not in {:?}", item.key, item.value, item.values);
            assert_ne!(item.title, item.key, "{} has no title", item.key);
        }
        assert_eq!(doc.to_text().into_bytes(), fs::read(real).unwrap());
    }
}
