//! Mod packages, format 1 (sdk/docs/mod_package.md): checking, installing, listing and switching them.
//!
//! The two JSON Schemas of the standard (sdk/schemas) are compiled into the program and applied as they are; the
//! rules the schemas leave to the loader (section 5 of the standard) are written out here, each with its number.
//! Check 5 (game build and API version of the running runtime) is the runtime's: this program cannot ask the
//! installed runtime for its API version. The game build is compared when the caller can supply it.

use std::collections::{HashMap, HashSet};
use std::fs;
use std::io::{self, Read};
use std::path::{Component as PathPart, Path, PathBuf};
use std::sync::OnceLock;

use serde_json::Value;

use crate::pe;

const MOD_SCHEMA: &str = include_str!("../../../../../schemas/mod.schema.json");
const SETTINGS_SCHEMA: &str = include_str!("../../../../../schemas/settings.schema.json");

pub const MANIFEST: &str = "mod.json";
pub const SETTINGS: &str = "settings.json";
pub const USER_SETTINGS: &str = "settings.user.json";
pub const DISABLED_MARK: &str = ".disabled";
pub const PACKAGE_EXT: &str = "g6mod";
/// Files of the player, never shipped and kept across an update (standard, section 1).
const PLAYER_FILES: [&str; 2] = [USER_SETTINGS, DISABLED_MARK];

const MAX_MANIFEST_BYTES: u64 = 64 << 10;
const MAX_SETTINGS_BYTES: u64 = 256 << 10;
const MAX_ENTRIES: usize = 20_000;
const MAX_UNPACKED_BYTES: u64 = 2 << 30;
const MAX_DEPTH: usize = 16;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Component {
    /// `plugin`, `luau`, `python`, `content` or `ui_content`.
    pub kind: String,
    pub path: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Requirement {
    pub id: String,
    pub range: Option<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Manifest {
    pub id: String,
    pub name: String,
    pub version: String,
    pub authors: Vec<String>,
    pub description: String,
    pub builds: Vec<String>,
    pub api: (u64, u64),
    /// Hosts listed under `requires.hosts` plus those the components need.
    pub hosts: Vec<String>,
    pub requires: Vec<Requirement>,
    pub components: Vec<Component>,
    pub after: Vec<String>,
    pub before: Vec<String>,
    pub conflicts: Vec<String>,
    /// Number of settings in settings.json; 0 without one.
    pub settings: usize,
}

fn validator(schema: &'static str, cell: &'static OnceLock<jsonschema::Validator>) -> &'static jsonschema::Validator {
    cell.get_or_init(|| {
        let schema: Value = serde_json::from_str(schema).expect("the embedded schema is JSON");
        jsonschema::validator_for(&schema).expect("the embedded schema compiles")
    })
}
fn mod_validator() -> &'static jsonschema::Validator {
    static CELL: OnceLock<jsonschema::Validator> = OnceLock::new();
    validator(MOD_SCHEMA, &CELL)
}
fn settings_validator() -> &'static jsonschema::Validator {
    static CELL: OnceLock<jsonschema::Validator> = OnceLock::new();
    validator(SETTINGS_SCHEMA, &CELL)
}

/// The first few schema errors as one line, or `Ok`.
fn schema_check(validator: &jsonschema::Validator, value: &Value, file: &str) -> Result<(), String> {
    let errors: Vec<String> = validator
        .iter_errors(value)
        .take(3)
        .map(|e| {
            let at = e.instance_path().to_string();
            let text: String = e.to_string().chars().take(220).collect();
            if at.is_empty() { text } else { format!("at {at}: {text}") }
        })
        .collect();
    if errors.is_empty() { Ok(()) } else { Err(format!("{file} does not follow the standard: {}", errors.join("; "))) }
}

fn read_json(path: &Path, max: u64, file: &str) -> Result<Value, String> {
    let len = fs::metadata(path).map_err(|_| format!("{file} is missing"))?.len();
    if len > max {
        return Err(format!("{file} is {len} bytes, more than the {max} allowed"));
    }
    let bytes = fs::read(path).map_err(|e| format!("{file}: {e}"))?;
    let text = std::str::from_utf8(&bytes).map_err(|_| format!("{file} is not UTF-8 text"))?;
    serde_json::from_str(text.strip_prefix('\u{feff}').unwrap_or(text)).map_err(|e| format!("{file} is not valid JSON: {e}"))
}

fn strings(v: Option<&Value>) -> Vec<String> {
    v.and_then(Value::as_array).into_iter().flatten().filter_map(|s| s.as_str().map(str::to_owned)).collect()
}

fn manifest_from(v: &Value) -> Manifest {
    let s = |key: &str| v.get(key).and_then(Value::as_str).unwrap_or_default().to_owned();
    let requires = v.get("requires");
    let components: Vec<Component> = v
        .get("components")
        .and_then(Value::as_array)
        .into_iter()
        .flatten()
        .map(|c| Component {
            kind: c.get("type").and_then(Value::as_str).unwrap_or_default().to_owned(),
            path: c.get("path").and_then(Value::as_str).unwrap_or_default().to_owned(),
        })
        .collect();
    let mut hosts = strings(requires.and_then(|r| r.get("hosts")));
    for kind in ["luau", "python"] {
        if components.iter().any(|c| c.kind == kind) && !hosts.iter().any(|h| h == kind) {
            hosts.push(kind.to_owned());
        }
    }
    let api = requires.and_then(|r| r.get("api"));
    let api_part = |key: &str| api.and_then(|a| a.get(key)).and_then(Value::as_u64).unwrap_or(0);
    Manifest {
        id: s("id"),
        name: s("name"),
        version: s("version"),
        authors: strings(v.get("authors")),
        description: s("description"),
        builds: strings(v.get("game").and_then(|g| g.get("builds"))),
        api: (api_part("major"), api_part("minor")),
        hosts,
        requires: requires
            .and_then(|r| r.get("mods"))
            .and_then(Value::as_array)
            .into_iter()
            .flatten()
            .map(|m| Requirement {
                id: m.get("id").and_then(Value::as_str).unwrap_or_default().to_owned(),
                range: m.get("version").and_then(Value::as_str).map(str::to_owned),
            })
            .collect(),
        components,
        after: strings(v.get("load").and_then(|l| l.get("after"))),
        before: strings(v.get("load").and_then(|l| l.get("before"))),
        conflicts: strings(v.get("conflicts")),
        settings: 0,
    }
}

/// The component's file or folder, after making sure the path stays inside `dir` and crosses no link.
fn resolve_inside(dir: &Path, rel: &str) -> Result<PathBuf, String> {
    let mut path = dir.to_path_buf();
    for part in Path::new(rel).components() {
        match part {
            PathPart::Normal(name) => path.push(name),
            PathPart::CurDir => {}
            _ => return Err(format!("component path '{rel}' leaves the package folder")),
        }
        if fs::symlink_metadata(&path).is_ok_and(|m| m.file_type().is_symlink()) {
            return Err(format!("component path '{rel}' goes through a link"));
        }
    }
    Ok(path)
}

/// Check 3 of the standard for one component.
fn check_component(dir: &Path, c: &Component) -> Result<(), String> {
    let path = resolve_inside(dir, &c.path)?;
    let wants_dir = matches!(c.kind.as_str(), "content" | "ui_content");
    let meta = fs::metadata(&path).map_err(|_| format!("{} component '{}' does not exist", c.kind, c.path))?;
    if wants_dir != meta.is_dir() {
        return Err(format!("{} component '{}' must be a {}", c.kind, c.path, if wants_dir { "folder" } else { "file" }));
    }
    if c.kind == "plugin" {
        let bytes = fs::read(&path).map_err(|e| format!("plugin '{}': {e}", c.path))?;
        let info = pe::parse(&bytes).map_err(|e| format!("plugin '{}': {e}", c.path))?;
        if info.machine != pe::MACHINE_AMD64 || !info.is_dll {
            return Err(format!("plugin '{}' is not an x64 DLL", c.path));
        }
        if !info.exports_name("g6_plugin_query") || !info.exports_name("g6_plugin_load") {
            return Err(format!("plugin '{}' does not export g6_plugin_query and g6_plugin_load", c.path));
        }
    }
    Ok(())
}

/// Why `value` is not acceptable for one entry of settings.json (section 4.1 "check" column), or `None`.
/// `setting` has already passed the schema.
pub fn value_error(setting: &Value, value: &Value) -> Option<String> {
    let kind = setting.get("type").and_then(Value::as_str).unwrap_or_default();
    let flag = |key: &str| setting.get(key).and_then(Value::as_bool).unwrap_or(false);
    match kind {
        "bool" => (!value.is_boolean()).then(|| "must be true or false".to_owned()),
        "int" => {
            let (Some(v), Some(min), Some(max)) = (value.as_i64(), setting.get("min").and_then(Value::as_i64), setting.get("max").and_then(Value::as_i64)) else {
                return Some("must be a whole number".into());
            };
            let step = setting.get("step").and_then(Value::as_i64).unwrap_or(1).max(1);
            if i32::try_from(v).is_err() || v < min || v > max {
                Some(format!("{v} is outside {min} to {max}"))
            } else if (v - min) % step != 0 {
                Some(format!("{v} is not {min} plus a multiple of the step {step}"))
            } else {
                None
            }
        }
        "float" => {
            let (Some(v), Some(min), Some(max)) = (value.as_f64(), setting.get("min").and_then(Value::as_f64), setting.get("max").and_then(Value::as_f64)) else {
                return Some("must be a number".into());
            };
            (!v.is_finite() || v < min || v > max).then(|| format!("{v} is outside {min} to {max}"))
        }
        "enum" => {
            let options = setting.get("options").and_then(Value::as_array);
            let known = options.into_iter().flatten().any(|o| o.get("value") == Some(value));
            (!value.is_string() || !known).then(|| format!("{value} is not one of the options"))
        }
        "string" => {
            let Some(text) = value.as_str() else { return Some("must be text".into()) };
            let max = setting.get("max_length").and_then(Value::as_u64).unwrap_or(0) as usize;
            if text.chars().any(char::is_control) {
                return Some("has control characters".into());
            }
            if text.chars().count() > max {
                return Some(format!("is longer than {max} characters"));
            }
            let pattern = setting.get("pattern").and_then(Value::as_str)?;
            // The pattern is applied by the JSON Schema engine, so it means here what it means in a schema.
            match jsonschema::validator_for(&serde_json::json!({ "type": "string", "pattern": pattern })) {
                Ok(v) => (!v.is_valid(value)).then(|| format!("does not match the pattern {pattern}")),
                Err(_) => Some(format!("the pattern {pattern} is not a valid regular expression")),
            }
        }
        "key" => match value.as_str() {
            Some("NONE") if !flag("allow_none") => Some("NONE is not allowed for this key".into()),
            Some(_) => {
                let schema = serde_json::json!({ "$ref": "#/$defs/keyName", "$defs": { "keyName": key_name_schema() } });
                match jsonschema::validator_for(&schema) {
                    Ok(v) => (!v.is_valid(value)).then(|| format!("{value} is not a key name of the standard")),
                    Err(e) => Some(format!("key name check unavailable: {e}")),
                }
            }
            None => Some("must be a key name".into()),
        },
        "color" => {
            let Some(text) = value.as_str() else { return Some("must be a colour like #RRGGBB".into()) };
            let hex = text.strip_prefix('#').unwrap_or("");
            let len_ok = hex.len() == 6 || (hex.len() == 8 && flag("alpha"));
            (!text.starts_with('#') || !len_ok || !hex.bytes().all(|b| b.is_ascii_hexdigit()))
                .then(|| format!("{text} is not #RRGGBB{}", if flag("alpha") { " or #RRGGBBAA" } else { "" }))
        }
        other => Some(format!("unknown setting type '{other}'")),
    }
}

/// The `keyName` definition of settings.schema.json, so key names are checked by the standard's own pattern.
fn key_name_schema() -> Value {
    static CELL: OnceLock<Value> = OnceLock::new();
    CELL.get_or_init(|| {
        let schema: Value = serde_json::from_str(SETTINGS_SCHEMA).expect("the embedded schema is JSON");
        schema["$defs"]["keyName"].clone()
    })
    .clone()
}

/// Check 4 of the standard. Returns the number of settings.
fn check_settings(dir: &Path) -> Result<usize, String> {
    let path = dir.join(SETTINGS);
    if !path.exists() {
        return Ok(0);
    }
    let doc = read_json(&path, MAX_SETTINGS_BYTES, SETTINGS)?;
    schema_check(settings_validator(), &doc, SETTINGS)?;
    let groups: HashSet<&str> = doc.get("groups").and_then(Value::as_array).into_iter().flatten().filter_map(|g| g.get("id").and_then(Value::as_str)).collect();
    if groups.len() != doc.get("groups").and_then(Value::as_array).map_or(0, Vec::len) {
        return Err(format!("{SETTINGS}: a group id is used twice"));
    }
    let settings = doc.get("settings").and_then(Value::as_array).cloned().unwrap_or_default();
    let mut kinds: HashMap<&str, &str> = HashMap::new();
    for s in &settings {
        let key = s.get("key").and_then(Value::as_str).unwrap_or_default();
        let kind = s.get("type").and_then(Value::as_str).unwrap_or_default();
        if kinds.insert(key, kind).is_some() {
            return Err(format!("{SETTINGS}: the key '{key}' is used twice"));
        }
    }
    for s in &settings {
        let key = s.get("key").and_then(Value::as_str).unwrap_or_default();
        let bad = |why: String| Err(format!("{SETTINGS}: setting '{key}': {why}"));
        let num = |field: &str| s.get(field).and_then(Value::as_f64);
        if let (Some(min), Some(max)) = (num("min"), num("max")) {
            if min > max {
                return bad(format!("min {min} is above max {max}"));
            }
        }
        if let Some(options) = s.get("options").and_then(Value::as_array) {
            let unique: HashSet<&str> = options.iter().filter_map(|o| o.get("value").and_then(Value::as_str)).collect();
            if unique.len() != options.len() {
                return bad("an option value is used twice".into());
            }
        }
        if let Some(why) = s.get("default").and_then(|d| value_error(s, d)) {
            return bad(format!("the default {why}"));
        }
        if let Some(group) = s.get("group").and_then(Value::as_str) {
            if !groups.contains(group) {
                return bad(format!("the group '{group}' does not exist"));
            }
        }
        if let Some(target) = s.get("visible_if").and_then(|v| v.get("key")).and_then(Value::as_str) {
            match kinds.get(target) {
                Some(&"bool") | Some(&"enum") => {}
                Some(_) => return bad(format!("visible_if names '{target}', which is not a bool or enum setting")),
                None => return bad(format!("visible_if names '{target}', which does not exist")),
            }
        }
    }
    Ok(settings.len())
}

/// Checks 1 to 4 of the standard on a package folder. `folder_is_id`: also require the folder to be named after
/// the id (check 2), as for an installed package.
pub fn check_dir(dir: &Path, folder_is_id: bool) -> Result<Manifest, String> {
    let doc = read_json(&dir.join(MANIFEST), MAX_MANIFEST_BYTES, MANIFEST)?;
    schema_check(mod_validator(), &doc, MANIFEST)?;
    let mut manifest = manifest_from(&doc);
    if folder_is_id && dir.file_name().and_then(|n| n.to_str()) != Some(manifest.id.as_str()) {
        return Err(format!("the folder is not named after the mod's id '{}'", manifest.id));
    }
    for c in &manifest.components {
        check_component(dir, c)?;
    }
    manifest.settings = check_settings(dir)?;
    Ok(manifest)
}

// ------------------------------------------------------------------ versions

/// (major, minor, patch, pre-release). A release sorts after its own pre-releases; two pre-releases of the same
/// numbers compare as text.
pub type Version = (u64, u64, u64, Option<String>);

pub fn parse_version(text: &str) -> Option<Version> {
    let (numbers, pre) = match text.split_once('-') {
        Some((n, p)) => (n, Some(p.to_owned())),
        None => (text, None),
    };
    let mut it = numbers.split('.').map(str::parse::<u64>);
    match (it.next(), it.next(), it.next(), it.next()) {
        (Some(Ok(a)), Some(Ok(b)), Some(Ok(c)), None) => Some((a, b, c, pre)),
        _ => None,
    }
}

fn version_cmp(a: &Version, b: &Version) -> std::cmp::Ordering {
    (a.0, a.1, a.2).cmp(&(b.0, b.1, b.2)).then_with(|| match (&a.3, &b.3) {
        (None, None) => std::cmp::Ordering::Equal,
        (None, Some(_)) => std::cmp::Ordering::Greater,
        (Some(_), None) => std::cmp::Ordering::Less,
        (Some(x), Some(y)) => x.cmp(y),
    })
}

/// Range forms of the standard: `=x.y.z`, `>=x.y.z`, `>=x.y.z <a.b.c`.
pub fn version_in_range(version: &str, range: &str) -> bool {
    let Some(v) = parse_version(version) else { return false };
    range.split(' ').all(|part| {
        let (op, rest) = if let Some(r) = part.strip_prefix(">=") {
            (">=", r)
        } else if let Some(r) = part.strip_prefix('<') {
            ("<", r)
        } else if let Some(r) = part.strip_prefix('=') {
            ("=", r)
        } else {
            return false;
        };
        let Some(bound) = parse_version(rest) else { return false };
        let ord = version_cmp(&v, &bound);
        match op {
            ">=" => ord != std::cmp::Ordering::Less,
            "<" => ord == std::cmp::Ordering::Less,
            _ => ord == std::cmp::Ordering::Equal,
        }
    })
}

// ------------------------------------------------------------------ installed packages

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Package {
    pub dir: PathBuf,
    /// The folder name (the id, for a package that passes its checks).
    pub folder: String,
    pub manifest: Result<Manifest, String>,
    pub enabled: bool,
    /// Why the package will not load although its own files are fine (checks 5 to 7).
    pub problems: Vec<String>,
}

impl Package {
    pub fn loadable(&self) -> bool {
        self.enabled && self.manifest.is_ok() && self.problems.is_empty()
    }
}

/// What the cross-package checks need to know about the surroundings.
pub struct Environment<'a> {
    /// Whether a language host (`luau`, `python`) is installed.
    pub host_installed: &'a dyn Fn(&str) -> bool,
    /// The game build the runtime last reported, when known.
    pub game_build: Option<&'a str>,
}

/// Every folder in `packages_dir` (names starting with '.' are work folders and skipped), sorted by folder name,
/// with checks 1 to 4 run on each and then checks 5 (build only), 6 and 7 across them.
pub fn scan(packages_dir: &Path, env: &Environment) -> Vec<Package> {
    let mut found: Vec<Package> = fs::read_dir(packages_dir)
        .into_iter()
        .flatten()
        .flatten()
        .filter(|e| e.metadata().is_ok_and(|m| m.is_dir()))
        .filter_map(|e| {
            let folder = e.file_name().to_string_lossy().into_owned();
            (!folder.starts_with('.')).then(|| Package {
                manifest: check_dir(&e.path(), true),
                enabled: !e.path().join(DISABLED_MARK).exists(),
                dir: e.path(),
                folder,
                problems: Vec::new(),
            })
        })
        .collect();
    found.sort_by(|a, b| a.folder.cmp(&b.folder));
    cross_check(&mut found, env);
    found
}

fn cross_check(packages: &mut [Package], env: &Environment) {
    let state: HashMap<String, (String, bool)> =
        packages.iter().filter_map(|p| p.manifest.as_ref().ok().map(|m| (m.id.clone(), (m.version.clone(), p.enabled)))).collect();
    let on = |id: &str| state.get(id).is_some_and(|(_, enabled)| *enabled);

    // Check 7: order edges "x loads before y" among enabled packages; a package on a cycle is refused.
    let mut before: HashMap<&str, Vec<&str>> = HashMap::new();
    for p in packages.iter().filter(|p| p.enabled) {
        let Ok(m) = &p.manifest else { continue };
        for dep in m.requires.iter().map(|r| r.id.as_str()).chain(m.after.iter().map(String::as_str)).filter(|id| on(id)) {
            before.entry(dep).or_default().push(&m.id);
        }
        for later in m.before.iter().map(String::as_str).filter(|id| on(id)) {
            before.entry(&m.id).or_default().push(later);
        }
    }
    let reaches_itself = |start: &str| {
        let mut stack: Vec<&str> = before.get(start).cloned().unwrap_or_default();
        let mut seen: HashSet<&str> = HashSet::new();
        while let Some(node) = stack.pop() {
            if node == start {
                return true;
            }
            if seen.insert(node) {
                stack.extend(before.get(node).into_iter().flatten().copied());
            }
        }
        false
    };
    let cyclic: HashSet<String> = state.keys().filter(|id| reaches_itself(id)).cloned().collect();

    // Enabled packages that name another one in their `conflicts`: the named one is refused too.
    let mut named_by: HashMap<String, Vec<String>> = HashMap::new();
    for p in packages.iter().filter(|p| p.enabled) {
        let Ok(m) = &p.manifest else { continue };
        for target in m.conflicts.iter().filter(|id| on(id)) {
            named_by.entry(target.clone()).or_default().push(m.id.clone());
        }
    }

    for p in packages.iter_mut() {
        let Ok(m) = &p.manifest else { continue };
        let mut problems = Vec::new();
        if let Some(build) = env.game_build {
            if !m.builds.iter().any(|b| b == build) {
                problems.push(format!("made for game build {}, the runtime last reported {build}", m.builds.join(", ")));
            }
        }
        for host in &m.hosts {
            if !(env.host_installed)(host) {
                problems.push(format!("needs the {host} host, which is not installed"));
            }
        }
        for r in &m.requires {
            match state.get(&r.id) {
                None => problems.push(format!("needs the mod '{}', which is not installed", r.id)),
                Some((_, false)) => problems.push(format!("needs the mod '{}', which is switched off", r.id)),
                Some((version, true)) => {
                    if let Some(range) = r.range.as_deref().filter(|range| !version_in_range(version, range)) {
                        problems.push(format!("needs '{}' {range}, installed is {version}", r.id));
                    }
                }
            }
        }
        if p.enabled {
            for other in m.conflicts.iter().filter(|id| on(id)) {
                problems.push(format!("conflicts with '{other}', which is also on: neither loads"));
            }
            for other in named_by.get(m.id.as_str()).into_iter().flatten().filter(|other| !m.conflicts.contains(other)) {
                problems.push(format!("'{other}' conflicts with this mod and is also on: neither loads"));
            }
            if cyclic.contains(&m.id) {
                problems.push("is part of a load-order cycle (requires / load.after / load.before)".to_owned());
            }
        }
        p.problems = problems;
    }
}

/// Switches a package on or off with the `.disabled` marker file.
pub fn set_enabled(dir: &Path, enable: bool) -> io::Result<()> {
    let mark = dir.join(DISABLED_MARK);
    match (enable, mark.exists()) {
        (true, true) => fs::remove_file(mark),
        (false, false) => fs::write(mark, b""),
        _ => Ok(()),
    }
}

// ------------------------------------------------------------------ install

/// A package unpacked into a work folder inside `packages\` and checked; nothing installed is touched yet.
#[derive(Debug)]
pub struct Staged {
    pub temp: PathBuf,
    pub manifest: Manifest,
    /// The version installed now under the same id, when there is one.
    pub replaces: Option<String>,
}

fn unsafe_entry_name(name: &str) -> Option<&'static str> {
    if name.is_empty() || name.contains('\0') {
        return Some("an empty or broken name");
    }
    if name.starts_with(['/', '\\']) || name.contains(':') {
        return Some("an absolute path or drive letter");
    }
    if name.contains('\\') {
        return Some("a backslash (package paths use /)");
    }
    if name.split('/').any(|part| part == "..") {
        return Some("'..'");
    }
    None
}

fn unzip(zip_path: &Path, into: &Path) -> Result<(), String> {
    let file = fs::File::open(zip_path).map_err(|e| e.to_string())?;
    let mut archive = zip::ZipArchive::new(file).map_err(|e| format!("not a readable zip file: {e}"))?;
    if archive.len() > MAX_ENTRIES {
        return Err(format!("more than {MAX_ENTRIES} entries"));
    }
    let mut total: u64 = 0;
    for i in 0..archive.len() {
        let mut entry = archive.by_index(i).map_err(|e| format!("entry {i}: {e}"))?;
        let name = entry.name().map_err(|e| format!("entry {i}: unreadable name: {e}"))?.into_owned();
        if let Some(why) = unsafe_entry_name(&name) {
            return Err(format!("entry '{name}' has {why}"));
        }
        if entry.is_symlink() {
            return Err(format!("entry '{name}' is a link"));
        }
        let trimmed = name.trim_end_matches('/');
        if PLAYER_FILES.contains(&trimmed) {
            return Err(format!("the package ships '{trimmed}', which belongs to the player"));
        }
        let out = trimmed.split('/').fold(into.to_path_buf(), |p, part| p.join(part));
        if entry.is_dir() {
            fs::create_dir_all(&out).map_err(|e| format!("{name}: {e}"))?;
            continue;
        }
        if let Some(parent) = out.parent() {
            fs::create_dir_all(parent).map_err(|e| format!("{name}: {e}"))?;
        }
        let mut target = fs::File::create(&out).map_err(|e| format!("{name}: {e}"))?;
        // Bounded by what is left of the budget, whatever size the entry claims.
        let left = MAX_UNPACKED_BYTES - total;
        let written = io::copy(&mut (&mut entry).take(left + 1), &mut target).map_err(|e| format!("{name}: {e}"))?;
        total += written;
        if total > MAX_UNPACKED_BYTES {
            return Err(format!("unpacks to more than {} MB", MAX_UNPACKED_BYTES >> 20));
        }
    }
    Ok(())
}

fn copy_tree(src: &Path, dst: &Path, depth: usize, files: &mut usize, bytes: &mut u64) -> Result<(), String> {
    if depth > MAX_DEPTH {
        return Err(format!("folders nested deeper than {MAX_DEPTH}"));
    }
    fs::create_dir_all(dst).map_err(|e| format!("{}: {e}", dst.display()))?;
    for entry in fs::read_dir(src).map_err(|e| format!("{}: {e}", src.display()))? {
        let entry = entry.map_err(|e| e.to_string())?;
        let ty = entry.file_type().map_err(|e| e.to_string())?;
        let name = entry.file_name();
        if ty.is_symlink() {
            return Err(format!("'{}' is a link", entry.path().display()));
        }
        // A working folder may hold the player's files; they are not part of the package.
        if depth == 0 && PLAYER_FILES.iter().any(|f| name.eq_ignore_ascii_case(f)) {
            continue;
        }
        if ty.is_dir() {
            copy_tree(&entry.path(), &dst.join(&name), depth + 1, files, bytes)?;
        } else {
            *files += 1;
            *bytes += fs::copy(entry.path(), dst.join(&name)).map_err(|e| format!("{}: {e}", entry.path().display()))?;
            if *files > MAX_ENTRIES || *bytes > MAX_UNPACKED_BYTES {
                return Err("the folder is too large to be a package".to_owned());
            }
        }
    }
    Ok(())
}

/// True for what this program accepts as a mod: a `.g6mod` file, or a folder with `mod.json` in it.
pub fn looks_like_package(source: &Path) -> bool {
    if source.is_dir() {
        source.join(MANIFEST).is_file()
    } else {
        source.extension().is_some_and(|e| e.eq_ignore_ascii_case(PACKAGE_EXT))
    }
}

/// Unpacks (a `.g6mod` zip) or copies (a package folder) into a work folder in `packages_dir` and runs checks 1
/// to 4. On any error the work folder is removed and nothing else has changed.
pub fn stage(source: &Path, packages_dir: &Path) -> Result<Staged, String> {
    let shown = source.file_name().unwrap_or_default().to_string_lossy().into_owned();
    if !looks_like_package(source) {
        return Err(format!("{shown} is not a mod package: only .{PACKAGE_EXT} files and package folders (with {MANIFEST}) are accepted"));
    }
    if source.starts_with(packages_dir) {
        return Err(format!("{shown} is already inside the packages folder"));
    }
    fs::create_dir_all(packages_dir).map_err(|e| format!("{}: {e}", packages_dir.display()))?;
    static COUNTER: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
    let n = COUNTER.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let temp = packages_dir.join(format!(".staging-{}-{n}", std::process::id()));
    let _ = fs::remove_dir_all(&temp);

    let result = (|| {
        if source.is_dir() {
            copy_tree(source, &temp, 0, &mut 0, &mut 0)?;
        } else {
            unzip(source, &temp)?;
            if !temp.join(MANIFEST).is_file() {
                return Err(format!("{MANIFEST} is not at the top of the zip (it must not sit inside a subfolder)"));
            }
        }
        let manifest = check_dir(&temp, false)?;
        if !source.is_dir() {
            let expected = format!("{}-{}.{PACKAGE_EXT}", manifest.id, manifest.version);
            if !shown.eq_ignore_ascii_case(&expected) {
                return Err(format!("the file must be named {expected} (id and version from its {MANIFEST})"));
            }
        }
        Ok(manifest)
    })();
    match result {
        Ok(manifest) => {
            let replaces = check_dir(&packages_dir.join(&manifest.id), true).ok().map(|m| m.version);
            let exists = packages_dir.join(&manifest.id).exists();
            Ok(Staged { temp, replaces: replaces.or(exists.then(|| "an unreadable version".to_owned())), manifest })
        }
        Err(e) => {
            let _ = fs::remove_dir_all(&temp);
            Err(format!("{shown}: {e}"))
        }
    }
}

/// Removes `.staging-*` folders a stopped earlier run left in `packages_dir`. Call once at start, before staging.
pub fn remove_stale_work_folders(packages_dir: &Path) {
    for entry in fs::read_dir(packages_dir).into_iter().flatten().flatten() {
        if entry.file_name().to_string_lossy().starts_with(".staging-") {
            let _ = fs::remove_dir_all(entry.path());
        }
    }
}

pub fn discard(staged: &Staged) {
    let _ = fs::remove_dir_all(&staged.temp);
}

/// Puts a staged package in place as `packages\<id>`. An installed version is replaced whole, except the
/// player's files (`settings.user.json`, `.disabled`), which move into the new folder. If the swap fails (for
/// example a DLL of the old version is in use), the old version stays and the staged copy is removed.
pub fn commit(staged: &Staged, packages_dir: &Path) -> Result<(), String> {
    let target = packages_dir.join(&staged.manifest.id);
    let fail = |what: &str, e: io::Error| {
        let _ = fs::remove_dir_all(&staged.temp);
        Err(format!("{}: {what}: {e}", staged.manifest.id))
    };
    if !target.exists() {
        return fs::rename(&staged.temp, &target).or_else(|e| fail("could not move into place", e));
    }
    for name in PLAYER_FILES {
        let old = target.join(name);
        if old.is_file() {
            if let Err(e) = fs::copy(&old, staged.temp.join(name)) {
                return fail("could not keep the player's files", e);
            }
        }
    }
    let old = packages_dir.join(format!(".old-{}-{}", staged.manifest.id, std::process::id()));
    let _ = fs::remove_dir_all(&old);
    if let Err(e) = fs::rename(&target, &old) {
        return fail("the installed version could not be moved away (is the game running?)", e);
    }
    if let Err(e) = fs::rename(&staged.temp, &target) {
        let _ = fs::rename(&old, &target);
        return fail("could not move into place", e);
    }
    let _ = fs::remove_dir_all(&old);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    fn example_dir() -> PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR")).join("..").join("..").join("..").join("..").join("examples").join("manual_transmission").join("package")
    }
    fn built_plugin() -> Option<PathBuf> {
        let dll = Path::new(env!("CARGO_MANIFEST_DIR")).join("..").join("..").join("build").join("trainer").join("g6trainer.dll");
        dll.is_file().then_some(dll)
    }
    fn root(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("g6loader-package-{}-{name}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }
    fn manifest_json(id: &str, version: &str, extra: &str) -> String {
        format!(
            r#"{{ "format": 1, "id": "{id}", "name": "Test {id}", "version": "{version}", "authors": ["t"],
                 "game": {{ "builds": ["1.0.2.1"] }}, "requires": {{ "api": {{ "major": 0, "minor": 4 }} {extra} }},
                 "components": [ {{ "type": "luau", "path": "luau/init.luau" }} ] }}"#
        )
    }
    /// A small valid package folder with one Luau component.
    fn make_package(parent: &Path, folder: &str, id: &str, version: &str, extra: &str) -> PathBuf {
        let dir = parent.join(folder);
        fs::create_dir_all(dir.join("luau")).unwrap();
        fs::write(dir.join(MANIFEST), manifest_json(id, version, extra)).unwrap();
        fs::write(dir.join("luau").join("init.luau"), "print('hi')").unwrap();
        dir
    }
    fn zip_of(files: &[(&str, &[u8])], path: &Path) {
        let mut z = zip::ZipWriter::new(fs::File::create(path).unwrap());
        for (name, bytes) in files {
            z.start_file(*name, zip::write::SimpleFileOptions::default()).unwrap();
            z.write_all(bytes).unwrap();
        }
        z.finish().unwrap();
    }
    fn env_all() -> Environment<'static> {
        Environment { host_installed: &|_| true, game_build: None }
    }

    #[test]
    fn the_standards_own_example_passes_the_schemas_and_fails_only_on_its_missing_dll() {
        let dir = example_dir();
        let doc = read_json(&dir.join(MANIFEST), MAX_MANIFEST_BYTES, MANIFEST).unwrap();
        schema_check(mod_validator(), &doc, MANIFEST).unwrap();
        assert_eq!(check_settings(&dir), Ok(10));
        // The example ships no built DLL, so check 3 refuses it by name.
        let err = check_dir(&dir, false).unwrap_err();
        assert!(err.contains("bin/manual_transmission.dll") && err.contains("does not exist"), "{err}");
    }

    #[test]
    fn the_example_with_a_real_plugin_installs_and_updates_keeping_the_players_files() {
        let Some(dll) = built_plugin() else {
            eprintln!("skipped: g6trainer.dll not built");
            return;
        };
        let r = root("real");
        let src = r.join("src").join("whatever");
        fs::create_dir_all(src.join("bin")).unwrap();
        for f in [MANIFEST, SETTINGS] {
            fs::copy(example_dir().join(f), src.join(f)).unwrap();
        }
        fs::copy(&dll, src.join("bin").join("manual_transmission.dll")).unwrap();
        let packages = r.join("packages");

        let staged = stage(&src, &packages).unwrap();
        assert_eq!((staged.manifest.id.as_str(), staged.manifest.settings, staged.replaces.clone()), ("manual_transmission", 10, None));
        commit(&staged, &packages).unwrap();
        let found = scan(&packages, &env_all());
        assert_eq!(found.len(), 1);
        assert!(found[0].loadable(), "{:?}", found[0]);

        // The player changes something, then an update arrives.
        set_enabled(&found[0].dir, false).unwrap();
        fs::write(found[0].dir.join(USER_SETTINGS), b"{\"format\":1}").unwrap();
        fs::write(found[0].dir.join("stale.txt"), b"old file").unwrap();
        let staged = stage(&src, &packages).unwrap();
        assert_eq!(staged.replaces.as_deref(), Some("0.1.0"));
        commit(&staged, &packages).unwrap();
        let dir = packages.join("manual_transmission");
        assert!(dir.join(DISABLED_MARK).is_file() && dir.join(USER_SETTINGS).is_file() && !dir.join("stale.txt").exists());
        assert_eq!(fs::read_dir(&packages).unwrap().count(), 1, "no work folder left behind");
        let _ = fs::remove_dir_all(&r);
    }

    #[test]
    fn loose_files_and_broken_packages_are_refused_and_leave_nothing_behind() {
        let r = root("refuse");
        let packages = r.join("packages");
        fs::write(r.join("trainer.dll"), b"x").unwrap();
        fs::write(r.join("mod.py"), b"x").unwrap();
        fs::create_dir_all(r.join("plain_folder")).unwrap();
        for loose in ["trainer.dll", "mod.py", "plain_folder", "missing.g6mod"] {
            assert!(stage(&r.join(loose), &packages).is_err(), "{loose}");
        }

        let cases: Vec<(&str, String, &str)> = vec![
            ("typo", manifest_json("typo", "1.0.0", "").replace("\"authors\"", "\"author\""), "does not follow the standard"),
            ("badver", manifest_json("badver", "1.0", ""), "does not follow the standard"),
            ("escape", manifest_json("escape", "1.0.0", "").replace("luau/init.luau", "../x.luau"), "does not follow the standard"),
            ("nofile", manifest_json("nofile", "1.0.0", "").replace("luau/init.luau", "luau/other.luau"), "does not exist"),
            ("notjson", "{ nope".to_owned(), "not valid JSON"),
        ];
        for (folder, manifest, expect) in cases {
            let dir = make_package(&r.join("src"), folder, folder, "1.0.0", "");
            fs::write(dir.join(MANIFEST), manifest).unwrap();
            let err = stage(&dir, &packages).unwrap_err();
            assert!(err.contains(expect), "{folder}: {err}");
        }
        // A plugin component that is not a plugin DLL.
        let dir = make_package(&r.join("src"), "fakedll", "fakedll", "1.0.0", "");
        fs::create_dir_all(dir.join("bin")).unwrap();
        fs::copy(Path::new(&std::env::var_os("SystemRoot").unwrap()).join("System32").join("version.dll"), dir.join("bin").join("a.dll")).unwrap();
        fs::write(dir.join(MANIFEST), manifest_json("fakedll", "1.0.0", "").replace(r#""type": "luau", "path": "luau/init.luau""#, r#""type": "plugin", "path": "bin/a.dll""#)).unwrap();
        assert!(stage(&dir, &packages).unwrap_err().contains("does not export g6_plugin_query"));

        assert_eq!(fs::read_dir(&packages).map(|d| d.count()).unwrap_or(0), 0, "nothing staged is left");
        let _ = fs::remove_dir_all(&r);
    }

    #[test]
    fn settings_rules_the_schema_leaves_to_the_loader() {
        let r = root("settings");
        let dir = make_package(&r, "s", "s", "1.0.0", "");
        let with = |settings: &str| {
            fs::write(dir.join(SETTINGS), format!(r#"{{ "format": 1, "groups": [{{ "id": "g", "label": "G" }}], "settings": [{settings}] }}"#)).unwrap();
            check_settings(&dir)
        };
        let int = |default: i32, extra: &str| format!(r#"{{ "key": "n", "type": "int", "label": "N", "default": {default}, "min": 0, "max": 100, "step": 10 {extra} }}"#);
        assert_eq!(with(&int(50, "")), Ok(1));
        assert!(with(&int(55, "")).unwrap_err().contains("multiple of the step"));
        assert!(with(&int(200, "")).unwrap_err().contains("outside"));
        assert!(with(&int(50, r#", "group": "nope""#)).unwrap_err().contains("group 'nope'"));
        assert!(with(&int(50, r#", "visible_if": { "key": "n", "equals": true }"#)).unwrap_err().contains("not a bool or enum"));
        assert!(with(&int(50, r#", "visible_if": { "key": "gone", "equals": true }"#)).unwrap_err().contains("does not exist"));
        assert!(with(&format!("{}, {}", int(50, ""), int(60, ""))).unwrap_err().contains("used twice"));
        assert!(with(r#"{ "key": "k", "type": "key", "label": "K", "default": "NONE" }"#).unwrap_err().contains("NONE is not allowed"));
        assert_eq!(with(r#"{ "key": "k", "type": "key", "label": "K", "default": "NONE", "allow_none": true }"#), Ok(1));
        assert!(with(r##"{ "key": "c", "type": "color", "label": "C", "default": "#11223344" }"##).unwrap_err().contains("#RRGGBB"));
        assert!(with(r#"{ "key": "t", "type": "string", "label": "T", "default": "abc", "max_length": 8, "pattern": "^[0-9]+$" }"#).unwrap_err().contains("pattern"));
        assert!(with(r#"{ "key": "e", "type": "enum", "label": "E", "default": "c", "options": [{"value":"a","label":"A"},{"value":"b","label":"B"}] }"#).unwrap_err().contains("not one of the options"));
        assert!(with(r#"{ "key": "e", "type": "bool", "label": "E", "default": 1 }"#).unwrap_err().contains("does not follow the standard"));
        let _ = fs::remove_dir_all(&r);
    }

    #[test]
    fn zip_rules() {
        let r = root("zip");
        let packages = r.join("packages");
        let manifest = manifest_json("zipped", "1.2.3", "");
        let good: Vec<(&str, &[u8])> = vec![(MANIFEST, manifest.as_bytes()), ("luau/init.luau", b"print(1)")];

        let ok = r.join("zipped-1.2.3.g6mod");
        zip_of(&good, &ok);
        let staged = stage(&ok, &packages).unwrap();
        commit(&staged, &packages).unwrap();
        assert!(packages.join("zipped").join("luau").join("init.luau").is_file());
        fs::remove_dir_all(packages.join("zipped")).unwrap();

        let wrong_name = r.join("zipped.g6mod");
        zip_of(&good, &wrong_name);
        assert!(stage(&wrong_name, &packages).unwrap_err().contains("must be named zipped-1.2.3.g6mod"));

        let bad_sets: Vec<(Vec<(&str, &[u8])>, &str)> = vec![
            (vec![("zipped/mod.json", manifest.as_bytes()), ("zipped/luau/init.luau", b"x")], "not at the top of the zip"),
            (vec![(MANIFEST, manifest.as_bytes()), ("luau/init.luau", b"x"), ("../evil.txt", b"x")], "'..'"),
            (vec![(MANIFEST, manifest.as_bytes()), ("luau/init.luau", b"x"), ("C:/evil.txt", b"x")], "drive letter"),
            (vec![(MANIFEST, manifest.as_bytes()), ("luau/init.luau", b"x"), ("/evil.txt", b"x")], "absolute path"),
            (vec![(MANIFEST, manifest.as_bytes()), ("luau/init.luau", b"x"), (USER_SETTINGS, b"{}")], "belongs to the player"),
            (vec![(MANIFEST, manifest.as_bytes()), ("luau/init.luau", b"x"), (DISABLED_MARK, b"")], "belongs to the player"),
        ];
        for (files, expect) in bad_sets {
            zip_of(&files, &ok);
            let err = stage(&ok, &packages).unwrap_err();
            assert!(err.contains(expect), "{expect}: {err}");
        }
        fs::write(&ok, b"this is not a zip").unwrap();
        assert!(stage(&ok, &packages).unwrap_err().contains("not a readable zip"));
        assert!(!r.join("evil.txt").exists());
        assert_eq!(fs::read_dir(&packages).unwrap().count(), 0);
        let _ = fs::remove_dir_all(&r);
    }

    #[test]
    fn dependencies_conflicts_hosts_builds_and_cycles() {
        let r = root("cross");
        let p = r.join("packages");
        make_package(&p, "base", "base", "1.2.0", "");
        make_package(&p, "needs_base", "needs_base", "1.0.0", r#", "mods": [{ "id": "base", "version": ">=1.0.0 <2.0.0" }]"#);
        make_package(&p, "needs_new", "needs_new", "1.0.0", r#", "mods": [{ "id": "base", "version": ">=1.3.0" }]"#);
        make_package(&p, "needs_gone", "needs_gone", "1.0.0", r#", "mods": [{ "id": "gone" }]"#);
        make_package(&p, "wrong_name", "other_id", "1.0.0", "");
        make_package(&p, ".staging-1-1", "ignored", "1.0.0", "");
        let find = |list: &[Package], f: &str| list.iter().find(|x| x.folder == f).unwrap().clone();

        let list = scan(&p, &env_all());
        assert_eq!(list.len(), 5, "the work folder is skipped");
        assert!(find(&list, "base").loadable() && find(&list, "needs_base").loadable());
        assert!(find(&list, "needs_new").problems[0].contains(">=1.3.0"));
        assert!(find(&list, "needs_gone").problems[0].contains("not installed"));
        assert!(find(&list, "wrong_name").manifest.unwrap_err().contains("not named after"));

        set_enabled(&p.join("base"), false).unwrap();
        let list = scan(&p, &env_all());
        assert!(!find(&list, "base").enabled);
        assert!(find(&list, "needs_base").problems[0].contains("switched off"));
        set_enabled(&p.join("base"), true).unwrap();

        let no_hosts = Environment { host_installed: &|_| false, game_build: Some("1.0.3.0") };
        let problems = find(&scan(&p, &no_hosts), "base").problems;
        assert!(problems.iter().any(|x| x.contains("luau host")) && problems.iter().any(|x| x.contains("1.0.3.0")), "{problems:?}");

        // Conflicts and a cycle.
        let with_top = |dir: &Path, field: &str| {
            let text = fs::read_to_string(dir.join(MANIFEST)).unwrap();
            let cut = text.rfind('}').unwrap();
            fs::write(dir.join(MANIFEST), format!("{}, {field} }}", &text[..cut])).unwrap();
        };
        with_top(&make_package(&p, "rival", "rival", "1.0.0", ""), r#""conflicts": ["base"]"#);
        with_top(&make_package(&p, "loop_a", "loop_a", "1.0.0", ""), r#""load": { "after": ["loop_b"] }"#);
        with_top(&make_package(&p, "loop_b", "loop_b", "1.0.0", ""), r#""load": { "after": ["loop_a"] }"#);
        let list = scan(&p, &env_all());
        assert!(find(&list, "rival").problems.iter().any(|x| x.contains("conflicts with 'base'")));
        assert!(find(&list, "loop_a").problems.iter().any(|x| x.contains("cycle")) && find(&list, "loop_b").problems.iter().any(|x| x.contains("cycle")));
        let _ = fs::remove_dir_all(&r);
    }

    #[test]
    fn version_ranges() {
        assert!(version_in_range("1.2.3", "=1.2.3") && !version_in_range("1.2.4", "=1.2.3"));
        assert!(version_in_range("1.2.3", ">=1.2.0") && !version_in_range("1.1.9", ">=1.2.0"));
        assert!(version_in_range("1.9.9", ">=1.2.0 <2.0.0") && !version_in_range("2.0.0", ">=1.2.0 <2.0.0"));
        assert!(!version_in_range("1.2.0-rc1", ">=1.2.0") && version_in_range("1.2.0", ">=1.2.0-rc1"));
        assert!(!version_in_range("1.2", ">=1.0.0") && !version_in_range("1.2.3", "~1.2.0"));
    }
}
