//! The window: sidebar, the four pages, dialogs and messages.

use std::collections::VecDeque;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, mpsc};
use std::time::{Duration, Instant, SystemTime};

use eframe::egui::{self, Align, Align2, Color32, CornerRadius, Frame, Layout as UiLayout, Margin, RichText, Stroke, TextEdit, Ui};

use crate::StartOptions;
use crate::config::{self, Config, LoadMethod};
use crate::deploy::{self, FileStatus, RUNTIME_FILES};
use crate::game::{self, GameStatus};
use crate::host::{self, Layout};
use crate::ini;
use crate::larpcfg::{self, Doc};
use crate::logtail::{Level, LogTail};
use crate::mods::{self, ModEntry, ModKind};
use crate::package::{self, Package, Staged};
use crate::theme;
use crate::widgets::{self, ButtonKind};

pub const APP_TITLE: &str = "8Ball";
const REFRESH_EVERY: Duration = Duration::from_secs(2);
const TOAST_TIME: Duration = Duration::from_secs(6);
/// How long g6inject waits for the game after Play (its own default, README "Loading under DexNom").
const INJECT_WAIT_AFTER_PLAY_MS: u32 = 300_000;
const INJECT_WAIT_RUNNING_MS: u32 = 15_000;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Page {
    Mods,
    Settings,
    Log,
    Emulator,
    Setup,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum LarpTab {
    Start,
    Game,
    Controls,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Tone {
    Info,
    Good,
    Warn,
    Error,
}

impl Tone {
    fn color(self) -> Color32 {
        match self {
            Tone::Info => theme::muted(),
            Tone::Good => theme::accent(),
            Tone::Warn => theme::warn(),
            Tone::Error => theme::error(),
        }
    }
}

struct Toast {
    tone: Tone,
    text: String,
    until: Instant,
}

struct Activity {
    at: Duration,
    tone: Tone,
    text: String,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum LogSource {
    Runtime,
    Loader,
}

#[derive(Clone, Copy, PartialEq, Eq, Default)]
enum RuntimeMode {
    #[default]
    Readonly,
    Observe,
    Full,
}

impl RuntimeMode {
    fn ini_value(self) -> &'static str {
        match self {
            RuntimeMode::Readonly => "readonly",
            RuntimeMode::Observe => "observe",
            RuntimeMode::Full => "full",
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Default)]
enum LogLevelSetting {
    Debug,
    #[default]
    Info,
    Warn,
}

/// What the runtime will read from its ini files (parsed the way runtime.cpp `load_config` does).
#[derive(Clone, Default, PartialEq, Eq)]
struct RuntimeSettings {
    ini_exists: bool,
    mode: RuntimeMode,
    overlay: bool,
    toggle_vk: u32,
    offline_attested: bool,
    content_overrides: bool,
    log_level: LogLevelSetting,
    python_ini_exists: bool,
    python_enable: bool,
    python_allow_unverified: bool,
    python_hot_reload: bool,
}

/// `[ui] toggle_key` as the runtime reads it: `wcstoul(value, base 0)`, and 0x2D when 0 or above 0xFE.
fn parse_toggle_vk(value: &str) -> u32 {
    let v = value.trim();
    let parsed = if let Some(hex) = v.strip_prefix("0x").or_else(|| v.strip_prefix("0X")) {
        u32::from_str_radix(hex, 16).ok()
    } else if v.len() > 1 && v.starts_with('0') {
        u32::from_str_radix(&v[1..], 8).ok()
    } else {
        v.parse().ok()
    };
    match parsed {
        Some(n) if (1..=0xFE).contains(&n) => n,
        _ => 0x2D,
    }
}

impl RuntimeSettings {
    fn load(layout: &Layout) -> Self {
        let f = layout.runtime_ini();
        let py = layout.python_ini();
        let lower = |section: &str, key: &str, default: &str| ini::read(&f, section, key, default).trim().to_ascii_lowercase();
        RuntimeSettings {
            ini_exists: f.is_file(),
            mode: match lower("runtime", "mode", "readonly").as_str() {
                "observe" => RuntimeMode::Observe,
                "full" => RuntimeMode::Full,
                _ => RuntimeMode::Readonly,
            },
            overlay: ini::read_bool(&f, "ui", "overlay", false),
            toggle_vk: parse_toggle_vk(&ini::read(&f, "ui", "toggle_key", "0x2D")),
            offline_attested: ini::read_bool(&f, "guard", "offline_attested", false),
            content_overrides: ini::read_bool(&f, "ui", "content_overrides", false),
            log_level: match lower("log", "level", "info").as_str() {
                "debug" => LogLevelSetting::Debug,
                "warn" => LogLevelSetting::Warn,
                _ => LogLevelSetting::Info,
            },
            python_ini_exists: py.is_file(),
            python_enable: ini::read_bool(&py, "python", "enable", false),
            python_allow_unverified: ini::read_bool(&py, "python", "allow_unverified", false),
            python_hot_reload: ini::read_bool(&py, "python", "hot_reload", false),
        }
    }
}

/// Windows virtual-key codes offered for the menu key.
const MENU_KEYS: [(u32, &str); 20] = [
    (0x2D, "Insert"),
    (0x2E, "Delete"),
    (0x24, "Home"),
    (0x23, "End"),
    (0x21, "Page Up"),
    (0x22, "Page Down"),
    (0x13, "Pause"),
    (0x91, "Scroll Lock"),
    (0x70, "F1"),
    (0x71, "F2"),
    (0x72, "F3"),
    (0x73, "F4"),
    (0x74, "F5"),
    (0x75, "F6"),
    (0x76, "F7"),
    (0x77, "F8"),
    (0x78, "F9"),
    (0x79, "F10"),
    (0x7A, "F11"),
    (0x7B, "F12"),
];

fn menu_key_name(vk: u32) -> String {
    MENU_KEYS.iter().find(|(k, _)| *k == vk).map_or_else(|| format!("key 0x{vk:02X}"), |(_, n)| (*n).to_owned())
}

fn python_mods_dir(layout: &Layout) -> PathBuf {
    layout.python_mods_dir(&ini::read(&layout.python_ini(), "python", "mods_dir", host::PYTHON_MODS_DEFAULT))
}

fn fmt_size(bytes: u64) -> String {
    match bytes {
        b if b < 1024 => format!("{b} B"),
        b if b < 1024 * 1024 => format!("{:.1} KB", b as f64 / 1024.0),
        b => format!("{:.1} MB", b as f64 / (1024.0 * 1024.0)),
    }
}

fn fmt_age(t: Option<SystemTime>) -> String {
    let Some(secs) = t.and_then(|t| SystemTime::now().duration_since(t).ok()).map(|d| d.as_secs()) else {
        return "changed just now".into();
    };
    match secs {
        0..60 => "changed just now".into(),
        60..3600 => format!("changed {} min ago", secs / 60),
        3600..86_400 => format!("changed {} h ago", secs / 3600),
        _ => format!("changed {} d ago", secs / 86_400),
    }
}

fn open_in_explorer(path: &Path) -> std::io::Result<()> {
    Command::new("explorer.exe").arg(path).spawn().map(|_| ())
}

fn reveal_in_explorer(path: &Path) -> std::io::Result<()> {
    Command::new("explorer.exe").arg("/select,").arg(path).spawn().map(|_| ())
}

#[derive(Default)]
struct PathEdits {
    larp: String,
    runtime: String,
    source: String,
    injector: String,
}

impl PathEdits {
    fn from_config(cfg: &Config) -> Self {
        let s = |p: &Path| p.to_string_lossy().into_owned();
        PathEdits { larp: s(&cfg.larp_dir), runtime: s(&cfg.runtime_dir), source: s(&cfg.source_dir), injector: s(&cfg.injector) }
    }
}

enum RowAction {
    Toggle(usize, bool),
    Reveal(usize),
    PackageToggle(usize, bool),
    PackageReveal(usize),
}

pub struct App {
    cfg_file: Option<PathBuf>,
    cfg: Config,
    edits: PathEdits,
    page: Page,
    started: Instant,
    status: Arc<Mutex<GameStatus>>,
    packages: Vec<Package>,
    /// Loose mod files that are not packages (older installs, the language hosts).
    mods: Vec<ModEntry>,
    filter: String,
    rt: RuntimeSettings,
    deploy: Vec<FileStatus>,
    last_refresh: Instant,
    log: LogTail,
    log_source: LogSource,
    log_min: Level,
    log_search: String,
    log_follow: bool,
    activity: Vec<Activity>,
    toasts: Vec<Toast>,
    /// Packages unpacked and checked that would replace an installed one: waiting for the user's yes.
    pending_replace: VecDeque<Staged>,
    inject_tx: mpsc::Sender<(Tone, String)>,
    inject_rx: mpsc::Receiver<(Tone, String)>,
    inject_busy: Arc<AtomicBool>,
    larp: LarpState,
}

impl App {
    pub fn new(cc: &eframe::CreationContext<'_>, opts: StartOptions) -> Self {
        let cfg_file = opts.config.or_else(config::default_path);
        let cfg = cfg_file.as_deref().map(Config::load).unwrap_or_default();
        theme::apply(&cc.egui_ctx, cfg.theme);
        let ctx = cc.egui_ctx.clone();
        let (inject_tx, inject_rx) = mpsc::channel();
        let page = match opts.page.as_deref() {
            Some("settings") => Page::Settings,
            Some("log") => Page::Log,
            Some("setup") => Page::Setup,
            Some("larp") => Page::Emulator,
            Some(_) => Page::Mods,
            None if cfg.layout().is_none() => Page::Setup,
            None => Page::Mods,
        };
        let mut app = App {
            edits: PathEdits::from_config(&cfg),
            cfg_file,
            cfg,
            page,
            started: Instant::now(),
            status: game::watch_status(move || ctx.request_repaint()),
            packages: Vec::new(),
            mods: Vec::new(),
            filter: String::new(),
            rt: RuntimeSettings::default(),
            deploy: Vec::new(),
            last_refresh: Instant::now(),
            log: LogTail::default(),
            log_source: LogSource::Runtime,
            log_min: Level::Debug,
            log_search: String::new(),
            log_follow: true,
            activity: Vec::new(),
            toasts: Vec::new(),
            pending_replace: VecDeque::new(),
            inject_tx,
            inject_rx,
            inject_busy: Arc::new(AtomicBool::new(false)),
            larp: LarpState::default(),
        };
        if let Some(layout) = app.layout() {
            package::remove_stale_work_folders(&layout.packages_dir());
        }
        app.refresh();
        app.refresh_deploy();
        app
    }

    fn layout(&self) -> Option<Layout> {
        self.cfg.layout()
    }

    fn game_status(&self) -> GameStatus {
        self.status.lock().unwrap_or_else(|e| e.into_inner()).clone()
    }

    fn note(&mut self, tone: Tone, text: impl Into<String>) {
        let text = text.into();
        self.activity.push(Activity { at: self.started.elapsed(), tone, text: text.clone() });
        if self.activity.len() > 2000 {
            self.activity.drain(..500);
        }
        self.toasts.push(Toast { tone, text, until: Instant::now() + TOAST_TIME });
        if self.toasts.len() > 4 {
            self.toasts.remove(0);
        }
    }

    fn refresh(&mut self) {
        self.last_refresh = Instant::now();
        match self.layout() {
            Some(layout) => {
                self.mods = mods::scan(&layout, &python_mods_dir(&layout));
                self.rt = RuntimeSettings::load(&layout);
                // The game build is left to the runtime (check 5): this program has no trusted source for it.
                let env = package::Environment { host_installed: &|host| layout.host_plugin(host).is_file(), game_build: None };
                self.packages = package::scan(&layout.packages_dir(), &env);
            }
            None => {
                self.packages.clear();
                self.mods.clear();
                self.rt = RuntimeSettings::default();
            }
        }
        if self.page == Page::Emulator {
            self.larp.reload(self.cfg.layout().as_ref().map(|l| l.larp_dir.as_path()));
        }
    }

    fn refresh_deploy(&mut self) {
        self.deploy = match self.layout() {
            Some(layout) if !self.cfg.source_dir.as_os_str().is_empty() => {
                RUNTIME_FILES.iter().map(|f| deploy::status(f, &self.cfg.source_dir, &layout.runtime_dir)).collect()
            }
            _ => Vec::new(),
        };
    }

    fn save_config(&mut self) {
        if let Some(file) = self.cfg_file.clone() {
            if let Err(e) = self.cfg.save(&file) {
                self.note(Tone::Error, format!("Could not save settings to {}: {e}", file.display()));
            }
        }
        self.refresh();
        self.refresh_deploy();
    }

    fn go(&mut self, page: Page) {
        self.page = page;
        self.refresh();
        if page == Page::Setup {
            self.refresh_deploy();
        }
    }

    fn write_runtime_ini(&mut self, section: &str, key: &str, value: &str) {
        let Some(layout) = self.layout() else { return };
        if let Err(e) = std::fs::create_dir_all(&layout.runtime_dir).and_then(|_| ini::write(&layout.runtime_ini(), section, key, value)) {
            self.note(Tone::Error, format!("Could not write [{section}] {key}: {e}"));
        }
        self.refresh();
    }

    fn write_python_ini(&mut self, key: &str, on: bool) {
        let Some(layout) = self.layout() else { return };
        if let Err(e) = ini::write(&layout.python_ini(), "python", key, if on { "1" } else { "0" }) {
            self.note(Tone::Error, format!("Could not write [python] {key}: {e}"));
        }
        self.refresh();
    }

    // ------------------------------------------------------------------ adding mods

    fn add_path(&mut self, path: &Path) {
        let Some(layout) = self.layout() else {
            self.note(Tone::Warn, "Choose the LarpCity folder on the Setup page first.");
            return;
        };
        // Only packages are accepted: a .g6mod file, or a package folder (mod.json inside).
        match package::stage(path, &layout.packages_dir()) {
            Err(e) => self.note(Tone::Error, e),
            Ok(staged) if staged.replaces.is_some() => self.pending_replace.push_back(staged),
            Ok(staged) => self.commit_package(staged),
        }
    }

    fn commit_package(&mut self, staged: Staged) {
        let Some(layout) = self.layout() else {
            package::discard(&staged);
            return;
        };
        let what = format!("{} {}", staged.manifest.name, staged.manifest.version);
        match package::commit(&staged, &layout.packages_dir()) {
            Ok(()) if staged.replaces.is_some() => self.note(Tone::Good, format!("Updated {what} (your settings and on/off state are kept)")),
            Ok(()) => self.note(Tone::Good, format!("Added {what}")),
            Err(e) => self.note(Tone::Error, e),
        }
        self.refresh();
    }

    fn pick_files(&mut self) {
        let picked = rfd::FileDialog::new().set_title("Add mod packages").add_filter("Mod package", &[package::PACKAGE_EXT]).pick_files();
        for path in picked.unwrap_or_default() {
            self.add_path(&path);
        }
    }

    fn pick_package_folder(&mut self) {
        if let Some(dir) = rfd::FileDialog::new().set_title("Add a package folder (it holds mod.json)").pick_folder() {
            self.add_path(&dir);
        }
    }

    // ------------------------------------------------------------------ game

    fn play(&mut self, ctx: &egui::Context) {
        let Some(layout) = self.layout() else {
            self.go(Page::Setup);
            return;
        };
        if let Err(e) = host::check_larp_dir(&layout.larp_dir) {
            self.note(Tone::Error, e);
            return;
        }
        match game::launch(&layout, self.cfg.series_s) {
            Ok(()) => {
                let script = layout.launch_script(self.cfg.series_s);
                self.note(Tone::Good, format!("Started {}", script.file_name().unwrap_or_default().to_string_lossy()));
                if self.cfg.load_method == LoadMethod::Inject {
                    self.start_inject(ctx, INJECT_WAIT_AFTER_PLAY_MS);
                }
            }
            Err(e) => self.note(Tone::Error, format!("Could not start the game: {e}")),
        }
    }

    fn start_inject(&mut self, ctx: &egui::Context, timeout_ms: u32) {
        let Some(layout) = self.layout() else { return };
        let injector = self.cfg.injector_path();
        let dll = layout.runtime_dll();
        if !injector.is_file() {
            self.note(Tone::Error, format!("{} not found: set the build folder or the injector path on the Setup page", injector.display()));
            return;
        }
        if !dll.is_file() {
            self.note(Tone::Error, format!("{} is not installed: use Install on the Setup page", dll.display()));
            return;
        }
        if self.inject_busy.swap(true, Ordering::SeqCst) {
            self.note(Tone::Info, "g6inject is already running.");
            return;
        }
        self.note(Tone::Info, format!("g6inject: waiting up to {} s for {}", timeout_ms / 1000, host::HOST_EXE));
        let (tx, busy, ctx) = (self.inject_tx.clone(), Arc::clone(&self.inject_busy), ctx.clone());
        std::thread::spawn(move || {
            let (lines_tx, lines_rx) = mpsc::channel::<String>();
            let forward = {
                let (tx, ctx) = (tx.clone(), ctx.clone());
                std::thread::spawn(move || {
                    for line in lines_rx {
                        let tone = if line.contains("ERROR:") { Tone::Error } else { Tone::Info };
                        let _ = tx.send((tone, line));
                        ctx.request_repaint();
                    }
                })
            };
            let result = game::run_injector(&injector, &dll, timeout_ms, &lines_tx);
            drop(lines_tx);
            let _ = forward.join();
            let summary = match result {
                Ok(0) => (Tone::Good, "Runtime loaded into the game.".to_owned()),
                Ok(7) => (Tone::Info, "The runtime is already loaded in the game.".to_owned()),
                Ok(code) => (Tone::Error, format!("g6inject failed: exit {code} ({})", game::inject_exit_name(code))),
                Err(e) => (Tone::Error, format!("g6inject could not run: {e}")),
            };
            let _ = tx.send(summary);
            busy.store(false, Ordering::SeqCst);
            ctx.request_repaint();
        });
    }

    fn install_runtime(&mut self) {
        let Some(layout) = self.layout() else { return };
        match deploy::install(&self.cfg.source_dir, &layout.runtime_dir) {
            Ok(lines) => {
                for line in &lines {
                    self.activity.push(Activity { at: self.started.elapsed(), tone: Tone::Info, text: line.clone() });
                }
                self.note(Tone::Good, format!("Runtime files are in {}", layout.runtime_dir.display()));
            }
            Err(e) => self.note(Tone::Error, e),
        }
        self.refresh();
        self.refresh_deploy();
    }

    // ------------------------------------------------------------------ frame

    fn per_frame(&mut self, ctx: &egui::Context) {
        while let Ok((tone, text)) = self.inject_rx.try_recv() {
            if text.starts_with('[') {
                // Raw g6inject lines go to the activity list only.
                self.activity.push(Activity { at: self.started.elapsed(), tone, text });
            } else {
                self.note(tone, text);
            }
        }
        let dropped: Vec<PathBuf> = ctx.input(|i| i.raw.dropped_files.iter().map(|f| f.path().to_path_buf()).collect());
        for path in dropped {
            self.add_path(&path);
        }
        if self.last_refresh.elapsed() >= REFRESH_EVERY {
            self.refresh();
        }
        let now = Instant::now();
        self.toasts.retain(|t| t.until > now);
        ctx.request_repaint_after(Duration::from_secs(1));
    }

    fn sidebar(&mut self, root: &mut Ui) {
        let ctx = &root.ctx().clone();
        let status = self.game_status();
        let enabled_mods = self.packages.iter().filter(|p| p.loadable()).count();
        egui::Panel::left("nav")
            .exact_size(220.0)
            .resizable(false)
            .show_separator_line(false)
            .frame(Frame::new().fill(theme::sidebar()).inner_margin(Margin::same(14)))
            .show(root, |ui| {
                theme::paint_sidebar(ui.painter(), ui.max_rect().expand(14.0));
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    ui.add_space(6.0);
                    ui.vertical(|ui| {
                        ui.spacing_mut().item_spacing.y = 0.0;
                        ui.label(RichText::new(APP_TITLE).font(theme::heading(17.0)).color(theme::text()));
                        ui.label(RichText::new("gta6mod runtime for LarpCity").font(theme::body(12.0)).color(theme::faint()));
                    });
                });
                ui.add_space(18.0);
                ui.spacing_mut().item_spacing.y = 4.0;
                for (page, label, count) in
                    [(Page::Mods, "Mods", Some(enabled_mods)), (Page::Settings, "Settings", None), (Page::Log, "Log", None), (Page::Emulator, "LarpCity", None), (Page::Setup, "Setup", None)]
                {
                    if widgets::nav_item(ui, label, self.page == page, count).clicked() {
                        self.go(page);
                    }
                }

                ui.with_layout(UiLayout::bottom_up(Align::Min), |ui| {
                    ui.spacing_mut().item_spacing.y = 8.0;
                    ui.add_space(2.0);
                    let width = ui.available_width();
                    let configured = self.layout().is_some_and(|l| host::check_larp_dir(&l.larp_dir).is_ok());
                    let inject = self.cfg.load_method == LoadMethod::Inject;
                    if !configured {
                        if widgets::button(ui, "Set up", ButtonKind::Primary, true, width).clicked() {
                            self.go(Page::Setup);
                        }
                    } else if !status.running() {
                        if widgets::button(ui, "Play", ButtonKind::Primary, true, width).clicked() {
                            self.play(ctx);
                        }
                    } else if inject && status.runtime_loaded == Some(false) {
                        let busy = self.inject_busy.load(Ordering::SeqCst);
                        let label = if busy { "Loading runtime..." } else { "Load runtime" };
                        if widgets::button(ui, label, ButtonKind::Primary, !busy, width).clicked() {
                            self.start_inject(ctx, INJECT_WAIT_RUNNING_MS);
                        }
                    } else {
                        widgets::button(ui, "Game is running", ButtonKind::Secondary, false, width);
                    }
                    ui.add_space(2.0);

                    // bottom_up: the last line added is the top one.
                    let installed = self.layout().is_some_and(|l| l.runtime_dll().is_file());
                    let (color, text) = match (status.running(), status.runtime_loaded) {
                        (true, Some(true)) => (theme::accent(), "Runtime loaded"),
                        (true, Some(false)) => (theme::warn(), "Runtime not loaded"),
                        (true, None) => (theme::faint(), "Runtime state unknown"),
                        (false, _) if installed => (theme::muted(), "Runtime installed"),
                        (false, _) => (theme::warn(), "Runtime not installed"),
                    };
                    widgets::status_line(ui, color, text);
                    match status.pids.as_slice() {
                        [] => widgets::status_line(ui, theme::faint(), "Game not running"),
                        [pid] => widgets::status_line(ui, theme::accent(), &format!("Game running (pid {pid})")),
                        many => widgets::status_line(ui, theme::warn(), &format!("{} game processes", many.len())),
                    }
                    ui.add_space(4.0);
                    widgets::hairline(ui);
                });
            });
    }

    // ------------------------------------------------------------------ Mods page

    fn page_mods(&mut self, ui: &mut Ui) {
        let on = self.packages.iter().filter(|p| p.enabled).count();
        let subtitle = match self.packages.len() {
            0 => "No packages installed yet".to_owned(),
            n => format!("{n} package{}: {on} on, {} off", if n == 1 { "" } else { "s" }, n - on),
        };
        widgets::page_title(ui, "Mods", &subtitle);

        let Some(layout) = self.layout() else {
            widgets::card(ui, |ui| {
                widgets::section_title(ui, "Choose your LarpCity folder first");
                widgets::muted(ui, "The loader needs to know where LarpCity is installed to find and add mods.");
                ui.add_space(4.0);
                if widgets::button(ui, "Open Setup", ButtonKind::Primary, true, 0.0).clicked() {
                    self.go(Page::Setup);
                }
            });
            return;
        };

        ui.horizontal(|ui| {
            ui.add(TextEdit::singleline(&mut self.filter).hint_text("Search mods").desired_width(280.0).margin(Margin::symmetric(10, 7)));
            ui.with_layout(UiLayout::right_to_left(Align::Center), |ui| {
                if widgets::button(ui, "Add mod", ButtonKind::Primary, true, 0.0).clicked() {
                    self.pick_files();
                }
                if widgets::button(ui, "Add package folder", ButtonKind::Secondary, true, 0.0).clicked() {
                    self.pick_package_folder();
                }
                if widgets::button(ui, "Refresh", ButtonKind::Ghost, true, 0.0).clicked() {
                    self.refresh();
                }
            });
        });
        ui.add_space(6.0);

        let status = self.game_status();
        let needle = self.filter.trim().to_lowercase();
        let mut actions = Vec::new();
        egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
            if status.running() {
                widgets::notice(ui, theme::warn(), "The game is running. Changes here apply the next time it starts.");
            }
            let warnings = self.runtime_warnings(&layout);
            if !warnings.is_empty() {
                widgets::notice(ui, theme::warn(), &warnings.join("\n"));
            }

            let pk_rows: Vec<usize> = (0..self.packages.len())
                .filter(|&i| {
                    let p = &self.packages[i];
                    let name = p.manifest.as_ref().map_or("", |m| m.name.as_str());
                    needle.is_empty() || p.folder.to_lowercase().contains(&needle) || name.to_lowercase().contains(&needle)
                })
                .collect();
            if !self.packages.is_empty() {
                widgets::notice(
                    ui,
                    theme::muted(),
                    "The runtime does not read the packages folder yet (the package standard is \"spec only\" as of 2026-12-08). \
                     Packages are checked and kept ready here; nothing in them runs until the runtime loads packages.",
                );
            }
            if !pk_rows.is_empty() {
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    widgets::section_title(ui, "Packages");
                    ui.label(RichText::new(pk_rows.len().to_string()).font(theme::body(13.0)).color(theme::faint()));
                    ui.with_layout(UiLayout::right_to_left(Align::Center), |ui| widgets::muted(ui, "Package standard, format 1"));
                });
                widgets::card(ui, |ui| {
                    ui.spacing_mut().item_spacing.y = 10.0;
                    for (n, &i) in pk_rows.iter().enumerate() {
                        if n > 0 {
                            widgets::hairline(ui);
                        }
                        package_row(ui, i, &self.packages[i], &mut actions);
                    }
                });
            }

            let mut shown = pk_rows.len();
            let mut loose_heading_done = false;
            for kind in ModKind::ALL {
                let rows: Vec<usize> = (0..self.mods.len())
                    .filter(|&i| self.mods[i].kind == kind && (needle.is_empty() || self.mods[i].name.to_lowercase().contains(&needle)))
                    .collect();
                if rows.is_empty() {
                    continue;
                }
                shown += rows.len();
                if !loose_heading_done {
                    loose_heading_done = true;
                    ui.add_space(14.0);
                    widgets::section_title(ui, "Loose files (not packages)");
                    widgets::muted(ui, "Found on disk from before the package standard, or part of a language host. They can be switched off here; new ones cannot be added.");
                }
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    widgets::section_title(ui, kind.heading());
                    ui.label(RichText::new(rows.len().to_string()).font(theme::body(13.0)).color(theme::faint()));
                    ui.with_layout(UiLayout::right_to_left(Align::Center), |ui| widgets::muted(ui, kind.loaded_by()));
                });
                widgets::card(ui, |ui| {
                    ui.spacing_mut().item_spacing.y = 10.0;
                    for (n, &i) in rows.iter().enumerate() {
                        if n > 0 {
                            widgets::hairline(ui);
                        }
                        mod_row(ui, i, &self.mods[i], &mut actions);
                    }
                });
            }
            if shown == 0 {
                ui.add_space(40.0);
                ui.vertical_centered(|ui| {
                    let (title, hint) = if self.mods.is_empty() && self.packages.is_empty() {
                        ("No mods yet", "Drop a .g6mod file on this window, or use Add mod.\nOnly mod packages are accepted: a .g6mod file, or a package folder with mod.json.")
                    } else {
                        ("No mod matches the search", "Clear the search box to see all mods.")
                    };
                    ui.label(RichText::new(title).font(theme::heading(17.0)).color(theme::text()));
                    ui.label(RichText::new(hint).font(theme::body(13.0)).color(theme::muted()));
                });
            }
            ui.add_space(12.0);
        });

        for action in actions {
            match action {
                RowAction::Toggle(i, enable) => {
                    let entry = self.mods[i].clone();
                    match mods::set_enabled(&entry, enable) {
                        Ok(_) => self.note(Tone::Info, format!("{} switched {}", entry.name, if enable { "on" } else { "off" })),
                        Err(e) => self.note(Tone::Error, format!("{}: {e}", entry.name)),
                    }
                    self.refresh();
                }
                RowAction::Reveal(i) => {
                    if let Err(e) = reveal_in_explorer(&self.mods[i].path) {
                        self.note(Tone::Error, format!("Could not open Explorer: {e}"));
                    }
                }
                RowAction::PackageToggle(i, enable) => {
                    let (dir, folder) = (self.packages[i].dir.clone(), self.packages[i].folder.clone());
                    match package::set_enabled(&dir, enable) {
                        Ok(()) => self.note(Tone::Info, format!("{folder} switched {}", if enable { "on" } else { "off" })),
                        Err(e) => self.note(Tone::Error, format!("{folder}: {e}")),
                    }
                    self.refresh();
                }
                RowAction::PackageReveal(i) => {
                    if let Err(e) = open_in_explorer(&self.packages[i].dir) {
                        self.note(Tone::Error, format!("Could not open Explorer: {e}"));
                    }
                }
            }
        }
    }

    /// Reasons the enabled mods on disk would not run, from the settings as the runtime will read them.
    fn runtime_warnings(&self, layout: &Layout) -> Vec<String> {
        let enabled = |kind: ModKind| self.mods.iter().any(|m| m.kind == kind && m.enabled);
        let any_sdk = enabled(ModKind::Plugin) || enabled(ModKind::Python) || enabled(ModKind::Luau) || self.packages.iter().any(|p| p.enabled);
        let mut out = Vec::new();
        if !any_sdk {
            return out;
        }
        if !layout.runtime_dll().is_file() {
            out.push("The runtime is not installed, so SDK plugins and script mods will not load. Install it on the Setup page.".into());
            return out;
        }
        if self.rt.mode != RuntimeMode::Full {
            out.push(format!("Runtime mode is \"{}\": plugins and script mods load only in mode \"full\" (Settings page).", self.rt.mode.ini_value()));
        }
        if !self.rt.offline_attested {
            out.push("The single-player guard is closed (offline_attested=0): every game call a mod makes is refused (Settings page).".into());
        }
        let plugin_on = |file: &str| self.mods.iter().any(|m| m.kind == ModKind::Plugin && m.enabled && m.name.eq_ignore_ascii_case(file));
        if enabled(ModKind::Python) {
            if !plugin_on("g6_python.dll") {
                out.push("Python mods need the Python host plugin g6_python.dll in the plugins folder.".into());
            } else if !self.rt.python_enable {
                out.push("Python mods are off: the Python host has enable=0 (Settings page).".into());
            }
        }
        if enabled(ModKind::Luau) && !plugin_on("g6_luau.dll") {
            out.push("Luau mods need the Luau host plugin g6_luau.dll in the plugins folder.".into());
        }
        out
    }

    // ------------------------------------------------------------------ Settings page

    fn page_settings(&mut self, ui: &mut Ui) {
        widgets::page_title(ui, "Settings", "What the runtime does at the next game start");
        let Some(layout) = self.layout() else {
            widgets::notice(ui, theme::warn(), "Choose the LarpCity folder on the Setup page first.");
            return;
        };
        let rt = self.rt.clone();
        egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
            if !rt.ini_exists {
                widgets::notice(ui, theme::muted(), "There is no gta6mod_runtime.ini yet. The first change creates it; every other key keeps the runtime's default.");
            }

            widgets::section_title(ui, "Runtime");
            widgets::card(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 12.0;
                let mut mode = rt.mode;
                widgets::setting_row(
                    ui,
                    "Mode",
                    "Read only: check the game build and write the log. Observe: also watch the game's script threads. Full: also load plugins and run mods.",
                    |ui| {
                        let options = [(RuntimeMode::Readonly, "Read only"), (RuntimeMode::Observe, "Observe"), (RuntimeMode::Full, "Full")];
                        if widgets::segmented(ui, &mut mode, &options) {
                            self.write_runtime_ini("runtime", "mode", mode.ini_value());
                        }
                    },
                );
                widgets::hairline(ui);
                let mut attested = rt.offline_attested;
                widgets::setting_row(
                    ui,
                    "I have blocked the game's network access",
                    "Mods may call game functions only when this is on and the runtime sees no connection to another computer. Leave it off until the block is in place.",
                    |ui| {
                        if widgets::toggle(ui, &mut attested).changed() {
                            self.write_runtime_ini("guard", "offline_attested", if attested { "1" } else { "0" });
                        }
                    },
                );
                widgets::hairline(ui);
                let mut level = rt.log_level;
                widgets::setting_row(ui, "Log detail", "How much the runtime writes to gta6mod_runtime.log.", |ui| {
                    let options = [(LogLevelSetting::Warn, "Warnings"), (LogLevelSetting::Info, "Normal"), (LogLevelSetting::Debug, "Everything")];
                    if widgets::segmented(ui, &mut level, &options) {
                        let value = match level {
                            LogLevelSetting::Debug => "debug",
                            LogLevelSetting::Info => "info",
                            LogLevelSetting::Warn => "warn",
                        };
                        self.write_runtime_ini("log", "level", value);
                    }
                });
            });

            ui.add_space(8.0);
            widgets::section_title(ui, "In-game menu");
            widgets::card(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 12.0;
                let mut overlay = rt.overlay;
                widgets::setting_row(ui, "Show the mod menu in the game", "Needs g6ui.dll next to the runtime and mode Full.", |ui| {
                    if widgets::toggle(ui, &mut overlay).changed() {
                        self.write_runtime_ini("ui", "overlay", if overlay { "1" } else { "0" });
                    }
                });
                widgets::hairline(ui);
                widgets::setting_row(ui, "Menu key", "Opens and closes the menu. LarpCity itself uses F7, F9 and F10.", |ui| {
                    let mut picked = None;
                    egui::ComboBox::from_id_salt("menu-key").width(150.0).selected_text(menu_key_name(rt.toggle_vk)).show_ui(ui, |ui| {
                        for (vk, name) in MENU_KEYS {
                            if ui.selectable_label(rt.toggle_vk == vk, name).clicked() {
                                picked = Some(vk);
                            }
                        }
                    });
                    if let Some(vk) = picked {
                        self.write_runtime_ini("ui", "toggle_key", &format!("0x{vk:02X}"));
                    }
                });
                widgets::hairline(ui);
                let mut content = rt.content_overrides;
                widgets::setting_row(ui, "Replace game UI files", "Loads edited .zmt files from the mods folder (content_overrides). Needs mode Full.", |ui| {
                    if widgets::toggle(ui, &mut content).changed() {
                        self.write_runtime_ini("ui", "content_overrides", if content { "1" } else { "0" });
                    }
                });
            });

            ui.add_space(8.0);
            widgets::section_title(ui, "Python mods");
            widgets::card(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 12.0;
                if !rt.python_ini_exists {
                    widgets::muted(ui, "No g6_python.ini in the plugins folder. Copy g6_python.dll and its g6_python.ini there to use Python mods.");
                    return;
                }
                let rows = [
                    ("enable", "Run Python mods", "Starts Python inside the game on the first script tick.", rt.python_enable),
                    ("allow_unverified", "Allow game functions not yet marked verified", "Mods that call game functions need this today.", rt.python_allow_unverified),
                    ("hot_reload", "Reload a mod when its file changes", "Lets you edit a mod while the game runs.", rt.python_hot_reload),
                ];
                for (n, (key, title, help, value)) in rows.into_iter().enumerate() {
                    if n > 0 {
                        widgets::hairline(ui);
                    }
                    let mut on = value;
                    widgets::setting_row(ui, title, help, |ui| {
                        if widgets::toggle(ui, &mut on).changed() {
                            self.write_python_ini(key, on);
                        }
                    });
                }
            });

            ui.add_space(8.0);
            ui.horizontal(|ui| {
                if widgets::button(ui, "Open settings file", ButtonKind::Secondary, rt.ini_exists, 0.0).clicked() {
                    if let Err(e) = open_in_explorer(&layout.runtime_ini()) {
                        self.note(Tone::Error, format!("Could not open the file: {e}"));
                    }
                }
                widgets::muted(ui, &layout.runtime_ini().display().to_string());
            });
            ui.add_space(12.0);
        });
    }

    // ------------------------------------------------------------------ Log page

    fn page_log(&mut self, ui: &mut Ui) {
        widgets::page_title(ui, "Log", "What the runtime and this loader reported");
        let log_path = self.layout().map(|l| l.runtime_log());
        if let Some(path) = &log_path {
            self.log.refresh(path);
        }
        ui.horizontal(|ui| {
            widgets::segmented(ui, &mut self.log_source, &[(LogSource::Runtime, "Runtime log"), (LogSource::Loader, "Loader activity")]);
            if self.log_source == LogSource::Runtime {
                widgets::segmented(ui, &mut self.log_min, &[(Level::Debug, "All"), (Level::Warn, "Warnings"), (Level::Error, "Errors")]);
                ui.add(TextEdit::singleline(&mut self.log_search).hint_text("Search").desired_width(200.0).margin(Margin::symmetric(10, 7)));
            }
            ui.with_layout(UiLayout::right_to_left(Align::Center), |ui| {
                if self.log_source == LogSource::Runtime {
                    let exists = log_path.as_ref().is_some_and(|p| p.is_file());
                    if widgets::button(ui, "Open file", ButtonKind::Secondary, exists, 0.0).clicked() {
                        if let Some(Err(e)) = log_path.as_deref().map(open_in_explorer) {
                            self.note(Tone::Error, format!("Could not open the log: {e}"));
                        }
                    }
                }
                widgets::toggle(ui, &mut self.log_follow);
                widgets::muted(ui, "Follow");
            });
        });
        ui.add_space(4.0);

        let follow = self.log_follow;
        let frame = Frame::new()
            .fill(theme::field())
            .stroke(Stroke::new(1.0, theme::border()))
            .corner_radius(CornerRadius::same(theme::RADIUS))
            .inner_margin(Margin::same(12));
        frame.show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.set_height(ui.available_height());
            ui.style_mut().wrap_mode = Some(egui::TextWrapMode::Extend);
            ui.spacing_mut().item_spacing = egui::vec2(10.0, 3.0);
            let row_height = ui.text_style_height(&egui::TextStyle::Monospace);
            ui.spacing_mut().interact_size.y = row_height;
            let area = egui::ScrollArea::both().auto_shrink([false, false]).stick_to_bottom(follow);
            match self.log_source {
                LogSource::Runtime => {
                    let needle = self.log_search.trim().to_lowercase();
                    let rows: Vec<usize> = (0..self.log.lines.len())
                        .filter(|&i| {
                            let l = &self.log.lines[i];
                            l.level >= self.log_min && (needle.is_empty() || l.text.to_lowercase().contains(&needle))
                        })
                        .collect();
                    if rows.is_empty() {
                        let text = match (&log_path, &self.log.error) {
                            (None, _) => "Choose the LarpCity folder on the Setup page first.".to_owned(),
                            (_, Some(e)) => format!("Could not read the log: {e}"),
                            (Some(p), _) if !p.is_file() => format!("No log yet. The runtime writes {} when it starts in the game.", p.display()),
                            _ => "No line matches the filter.".to_owned(),
                        };
                        ui.label(RichText::new(text).font(theme::body(13.0)).color(theme::muted()));
                        return;
                    }
                    area.show_rows(ui, row_height, rows.len(), |ui, range| {
                        if self.log.truncated && range.start == 0 {
                            ui.label(RichText::new("(older lines are in the file)").font(theme::mono(12.5)).color(theme::faint()));
                        }
                        for &i in &rows[range] {
                            let line = &self.log.lines[i];
                            let color = match line.level {
                                Level::Error => theme::error(),
                                Level::Warn => theme::warn(),
                                Level::Info => theme::text(),
                                Level::Debug => theme::muted(),
                            };
                            ui.horizontal(|ui| {
                                ui.label(RichText::new(format!("{:>10}", line.time)).font(theme::mono(12.5)).color(theme::faint()));
                                ui.label(RichText::new(&line.text).font(theme::mono(12.5)).color(color));
                            });
                        }
                    });
                }
                LogSource::Loader => {
                    if self.activity.is_empty() {
                        ui.label(RichText::new("Nothing yet. Actions you take in this window are listed here.").font(theme::body(13.0)).color(theme::muted()));
                        return;
                    }
                    area.show_rows(ui, row_height, self.activity.len(), |ui, range| {
                        for a in &self.activity[range] {
                            let secs = a.at.as_secs();
                            ui.horizontal(|ui| {
                                ui.label(RichText::new(format!("{:>4}:{:02}", secs / 60, secs % 60)).font(theme::mono(12.5)).color(theme::faint()));
                                let color = if a.tone == Tone::Info { theme::text() } else { a.tone.color() };
                                ui.label(RichText::new(&a.text).font(theme::mono(12.5)).color(color));
                            });
                        }
                    });
                }
            }
        });
    }

    // ------------------------------------------------------------------ Setup page

    fn page_setup(&mut self, ui: &mut Ui, ctx: &egui::Context) {
        widgets::page_title(ui, "Setup", "Where things are and how the runtime gets into the game");
        let status = self.game_status();
        egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
            widgets::section_title(ui, "Appearance");
            widgets::card(ui, |ui| {
                let mut picked = self.cfg.theme;
                widgets::setting_row(ui, "Theme", "Sunset: purple, pink and orange. Midnight: neutral dark with green.", |ui| {
                    if widgets::segmented(ui, &mut picked, &theme::ThemeId::ALL) {
                        self.cfg.theme = picked;
                        theme::set(ctx, picked);
                        self.save_config();
                    }
                });
            });
            ui.add_space(8.0);
            widgets::section_title(ui, "LarpCity");
            widgets::card(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 10.0;
                widgets::muted(ui, "The folder that holds series-x.cmd and the bin folder with larp.exe.");
                if path_row(ui, &mut self.edits.larp, "LarpCity folder", true) {
                    self.cfg.larp_dir = host::normalize_larp_dir(Path::new(self.edits.larp.trim()));
                    self.edits.larp = self.cfg.larp_dir.to_string_lossy().into_owned();
                    self.save_config();
                }
                match host::check_larp_dir(&self.cfg.larp_dir) {
                    Ok(()) => widgets::status_line(ui, theme::accent(), "LarpCity found"),
                    Err(e) => widgets::status_line(ui, theme::warn(), &e),
                }
                widgets::hairline(ui);
                let mut series_s = self.cfg.series_s;
                widgets::setting_row(ui, "Play starts", "The same scripts you would double-click in the LarpCity folder.", |ui| {
                    if widgets::segmented(ui, &mut series_s, &[(false, "series-x.cmd"), (true, "series-s.cmd")]) {
                        self.cfg.series_s = series_s;
                        self.save_config();
                    }
                });
            });

            ui.add_space(8.0);
            widgets::section_title(ui, "Runtime");
            widgets::card(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 10.0;
                let mut method = self.cfg.load_method;
                widgets::setting_row(ui, "How the runtime is loaded", "", |ui| {
                    let options = [(LoadMethod::HostMods, "LarpCity mods folder"), (LoadMethod::Inject, "Inject (g6inject)")];
                    if widgets::segmented(ui, &mut method, &options) {
                        self.cfg.load_method = method;
                        self.save_config();
                    }
                });
                match self.cfg.load_method {
                    LoadMethod::HostMods => widgets::muted(
                        ui,
                        "The runtime sits in Larp\\mods and LarpCity loads it by itself at every start, like any other mod there. \
                         This way has not been tried in the game yet.",
                    ),
                    LoadMethod::Inject => {
                        widgets::muted(
                            ui,
                            "The runtime sits in its own folder. After Play, g6inject waits for the game and loads the runtime into it. \
                             This way worked with LarpCity on 2026-12-08 (runtime in read-only mode).",
                        );
                        if path_row(ui, &mut self.edits.runtime, "Runtime folder (empty: Larp\\gta6mod)", true) {
                            self.cfg.runtime_dir = PathBuf::from(self.edits.runtime.trim());
                            self.save_config();
                        }
                        if path_row(ui, &mut self.edits.injector, "g6inject.exe (empty: in the build folder)", false) {
                            self.cfg.injector = PathBuf::from(self.edits.injector.trim());
                            self.save_config();
                        }
                        if self.layout().is_some_and(|l| l.runtime_in_host_mods()) {
                            widgets::notice(ui, theme::warn(), "This runtime folder is one LarpCity loads mods from, so LarpCity loads the runtime itself. Pick another folder for injecting.");
                        }
                    }
                }
                if let Some(layout) = self.layout() {
                    widgets::muted(ui, &format!("Runtime folder: {}", layout.runtime_dir.display()));
                }
                widgets::hairline(ui);

                widgets::muted(ui, "Build folder to install the runtime from (sdk\\runtime\\loader\\build after build.cmd).");
                if path_row(ui, &mut self.edits.source, "Build folder", true) {
                    self.cfg.source_dir = PathBuf::from(self.edits.source.trim());
                    self.save_config();
                }
                if !self.deploy.is_empty() {
                    for (file, state) in RUNTIME_FILES.iter().zip(self.deploy.clone()) {
                        let (color, text) = match state {
                            FileStatus::NoSource if file.required => (theme::error(), "missing in the build folder"),
                            FileStatus::NoSource => (theme::faint(), "not in the build folder (optional)"),
                            FileStatus::NotInstalled => (theme::warn(), "not installed"),
                            FileStatus::UpToDate => (theme::accent(), "installed, same as the build"),
                            FileStatus::Differs => (theme::warn(), "installed, differs from the build"),
                            FileStatus::KeptUserCopy => (theme::accent(), "installed (your copy is kept)"),
                        };
                        widgets::status_line(ui, color, &format!("{}  -  {}: {text}", file.name, file.what));
                    }
                }
                ui.horizontal(|ui| {
                    let ready = self.layout().is_some() && !self.cfg.source_dir.as_os_str().is_empty();
                    let needed = self.deploy.iter().any(|s| matches!(s, FileStatus::NotInstalled | FileStatus::Differs));
                    let locked = status.runtime_loaded == Some(true);
                    if widgets::button(ui, "Install / update runtime", ButtonKind::Primary, ready && needed && !locked, 0.0).clicked() {
                        self.install_runtime();
                    }
                    if widgets::button(ui, "Check again", ButtonKind::Ghost, ready, 0.0).clicked() {
                        self.refresh_deploy();
                    }
                    if locked {
                        widgets::muted(ui, "The game has the runtime loaded: close the game to update it.");
                    } else if ready && !needed && !self.deploy.is_empty() {
                        widgets::muted(ui, "Nothing to install.");
                    }
                });
                if self.cfg.load_method == LoadMethod::Inject && status.running() && status.runtime_loaded == Some(false) {
                    let busy = self.inject_busy.load(Ordering::SeqCst);
                    if widgets::button(ui, "Load runtime into the running game", ButtonKind::Secondary, !busy, 0.0).clicked() {
                        self.start_inject(ctx, INJECT_WAIT_RUNNING_MS);
                    }
                }
            });

            if let Some(layout) = self.layout() {
                ui.add_space(8.0);
                widgets::section_title(ui, "Folders");
                widgets::card(ui, |ui| {
                    ui.spacing_mut().item_spacing.y = 10.0;
                    let folders = [
                        ("Mod packages", layout.packages_dir()),
                        ("Native mods", layout.native_install_dir()),
                        ("SDK plugins", layout.plugins_dir()),
                        ("Python mods", python_mods_dir(&layout)),
                        ("Luau mods", layout.luau_mods_dir()),
                    ];
                    for (n, (label, dir)) in folders.into_iter().enumerate() {
                        if n > 0 {
                            widgets::hairline(ui);
                        }
                        widgets::setting_row(ui, label, &dir.display().to_string(), |ui| {
                            if widgets::button(ui, "Open", ButtonKind::Secondary, true, 0.0).clicked() {
                                if let Err(e) = std::fs::create_dir_all(&dir).and_then(|_| open_in_explorer(&dir)) {
                                    self.note(Tone::Error, format!("{}: {e}", dir.display()));
                                }
                            }
                        });
                    }
                });
            }
            ui.add_space(12.0);
        });
    }

    // ------------------------------------------------------------------ overlays

    fn replace_dialog(&mut self, ctx: &egui::Context) {
        let Some(staged) = self.pending_replace.front() else { return };
        let (name, id, new, old) = (staged.manifest.name.clone(), staged.manifest.id.clone(), staged.manifest.version.clone(), staged.replaces.clone().unwrap_or_default());
        let mut choice = None;
        egui::Modal::new(egui::Id::unique("replace-mod")).show(ctx, |ui| {
            ui.set_width(420.0);
            ui.label(RichText::new(format!("Replace {name}?")).font(theme::heading(17.0)).color(theme::text()));
            let what = format!("Installed: {old}. New: {new}. The installed files are replaced; your settings and the on/off state are kept.");
            ui.label(RichText::new(what).font(theme::body(13.5)).color(theme::muted()));
            ui.label(RichText::new(format!("packages\\{id}")).font(theme::mono(12.0)).color(theme::faint()));
            ui.add_space(8.0);
            ui.with_layout(UiLayout::right_to_left(Align::Center), |ui| {
                if widgets::button(ui, "Replace", ButtonKind::Primary, true, 0.0).clicked() {
                    choice = Some(true);
                }
                if widgets::button(ui, "Keep the old one", ButtonKind::Secondary, true, 0.0).clicked() {
                    choice = Some(false);
                }
            });
        });
        if let (Some(replace), Some(staged)) = (choice, self.pending_replace.front().is_some().then(|| self.pending_replace.pop_front()).flatten()) {
            if replace {
                self.commit_package(staged);
            } else {
                package::discard(&staged);
            }
        }
    }

    fn toasts(&self, ctx: &egui::Context) {
        if self.toasts.is_empty() {
            return;
        }
        egui::Area::new(egui::Id::unique("toasts")).anchor(Align2::RIGHT_BOTTOM, [-20.0, -20.0]).order(egui::Order::Foreground).interactable(false).show(ctx, |ui| {
            ui.spacing_mut().item_spacing.y = 8.0;
            for toast in &self.toasts {
                Frame::new()
                    .fill(theme::card_hover())
                    .stroke(Stroke::new(1.0, toast.tone.color().gamma_multiply(0.6)))
                    .corner_radius(CornerRadius::same(theme::RADIUS))
                    .inner_margin(Margin::symmetric(14, 10))
                    .show(ui, |ui| {
                        ui.set_width(360.0);
                        ui.horizontal_top(|ui| {
                            let (dot, _) = ui.allocate_exact_size(egui::vec2(8.0, 18.0), egui::Sense::hover());
                            ui.painter().circle_filled(dot.center(), 4.0, toast.tone.color());
                            ui.add(egui::Label::new(RichText::new(&toast.text).font(theme::body(13.0)).color(theme::text())).wrap());
                        });
                    });
            }
        });
    }

    fn drop_hint(&self, ctx: &egui::Context) {
        if ctx.input(|i| i.raw.hovered_files.is_empty()) {
            return;
        }
        let rect = ctx.content_rect();
        let painter = ctx.layer_painter(egui::LayerId::new(egui::Order::Foreground, egui::Id::unique("drop-hint")));
        painter.rect_filled(rect, 0.0, Color32::from_black_alpha(190));
        painter.text(rect.center(), Align2::CENTER_CENTER, "Drop .g6mod packages to add them", theme::heading(24.0), theme::text());
    }
}

// ------------------------------------------------------------------ LarpCity page

/// What is on disk of LarpCity's own settings files, and the text boxes being edited.
struct LarpState {
    tab: LarpTab,
    settings: Vec<(PathBuf, Doc)>,
    selected: usize,
    options: Option<Doc>,
    controls: Option<Doc>,
    controls_stamp: Option<(u64, Option<SystemTime>)>,
    control_edits: Vec<String>,
    has_example: bool,
    filter: String,
    budget_edit: String,
    budget_on_disk: String,
    /// Text being typed for settings that take any text, by "section/key". Emptied after each write.
    free_edits: std::collections::HashMap<String, String>,
}

impl Default for LarpState {
    fn default() -> Self {
        LarpState {
            tab: LarpTab::Game,
            settings: Vec::new(),
            selected: 0,
            options: None,
            controls: None,
            controls_stamp: None,
            control_edits: Vec::new(),
            has_example: false,
            filter: String::new(),
            budget_edit: String::new(),
            budget_on_disk: String::new(),
            free_edits: std::collections::HashMap::new(),
        }
    }
}

impl LarpState {
    fn reload(&mut self, larp_dir: Option<&Path>) {
        let Some(dir) = larp_dir else {
            *self = LarpState { tab: self.tab, ..Default::default() };
            return;
        };
        self.settings = larpcfg::settings_paths(dir).into_iter().filter_map(|p| Doc::load(&p).ok().map(|d| (p, d))).collect();
        self.selected = self.selected.min(self.settings.len().saturating_sub(1));
        self.options = Doc::load(&larpcfg::options_path(dir)).ok();
        self.has_example = larpcfg::controls_example_path(dir).is_file();

        // The text boxes follow the files, but only when the file changed, so typing is not overwritten.
        let budget = self.option("stream_budget", larpcfg::STREAM_BUDGET_DEFAULT);
        if budget != self.budget_on_disk {
            self.budget_edit = if budget == larpcfg::STREAM_BUDGET_DEFAULT { String::new() } else { budget.clone() };
            self.budget_on_disk = budget;
        }
        let controls = larpcfg::controls_path(dir);
        let stamp = std::fs::metadata(&controls).ok().map(|m| (m.len(), m.modified().ok()));
        if stamp != self.controls_stamp || (stamp.is_some() && self.controls.is_none()) {
            self.controls = Doc::load(&controls).ok();
            self.control_edits = self.controls.iter().flat_map(|d| d.items.iter().map(|i| i.value.clone())).collect();
            self.controls_stamp = stamp;
        }
    }

    /// The value launch.ps1 will use for an options.ini key: the file's, else its built-in default.
    fn option(&self, key: &str, default: &str) -> String {
        self.options.as_ref().and_then(|d| d.get("", key)).map_or_else(|| default.to_owned(), |i| i.value.to_ascii_lowercase())
    }
}

fn section_heading(name: &str) -> String {
    let mut chars = name.chars();
    match chars.next() {
        Some(first) => first.to_uppercase().chain(chars).collect(),
        None => "Settings".to_owned(),
    }
}

impl App {
    fn page_larp(&mut self, ui: &mut Ui) {
        widgets::page_title(ui, "LarpCity", "The emulator's own settings, as kept in its files");
        let Some(larp_dir) = self.layout().map(|l| l.larp_dir) else {
            widgets::notice(ui, theme::warn(), "Choose the LarpCity folder on the Setup page first.");
            return;
        };
        let running = self.game_status().running();
        ui.horizontal(|ui| {
            let tabs = [(LarpTab::Game, "Game and graphics"), (LarpTab::Start, "Start options"), (LarpTab::Controls, "Keys and mouse")];
            widgets::segmented(ui, &mut self.larp.tab, &tabs);
            if self.larp.tab == LarpTab::Game {
                ui.add(TextEdit::singleline(&mut self.larp.filter).hint_text("Search settings").desired_width(240.0).margin(Margin::symmetric(10, 7)));
            }
        });
        ui.add_space(4.0);
        egui::ScrollArea::vertical().auto_shrink([false, false]).show(ui, |ui| {
            match self.larp.tab {
                LarpTab::Start => self.larp_start(ui, &larp_dir, running),
                LarpTab::Game => self.larp_game(ui, running),
                LarpTab::Controls => self.larp_controls(ui, &larp_dir, running),
            }
            ui.add_space(12.0);
        });
    }

    fn file_footer(&mut self, ui: &mut Ui, path: &Path) {
        ui.add_space(4.0);
        ui.horizontal(|ui| {
            if widgets::button(ui, "Open file", ButtonKind::Secondary, path.is_file(), 0.0).clicked() {
                if let Err(e) = open_in_explorer(path) {
                    self.note(Tone::Error, format!("Could not open the file: {e}"));
                }
            }
            widgets::muted(ui, &path.display().to_string());
        });
    }

    fn larp_start(&mut self, ui: &mut Ui, larp_dir: &Path, running: bool) {
        if running {
            widgets::notice(ui, theme::warn(), "LarpCity is running. These are read when the game starts, so a change applies at the next start.");
        }
        let mut write: Option<(&str, String)> = None;
        widgets::card(ui, |ui| {
            ui.spacing_mut().item_spacing.y = 12.0;
            let current = self.larp.option("frame_rate", larpcfg::FRAME_RATE_DEFAULT);
            let mut rate = larpcfg::FRAME_RATES.iter().copied().find(|r| *r == current).unwrap_or("");
            widgets::setting_row(
                ui,
                "Frame rate",
                "Frames a second the game aims for. The game's own is 30. This wins over the frame-rate cap in the F10 menu.",
                |ui| {
                    let options: Vec<(&str, &str)> = larpcfg::FRAME_RATES.iter().map(|r| (*r, *r)).collect();
                    if widgets::segmented(ui, &mut rate, &options) {
                        write = Some(("frame_rate", rate.to_owned()));
                    }
                },
            );
            if rate.is_empty() {
                widgets::notice(ui, theme::error(), &format!("options.ini has frame_rate = {current}, which the start script refuses. Pick one of the three."));
            }
            widgets::hairline(ui);
            let on_disk = self.larp.budget_on_disk.clone();
            let mut custom = on_disk != larpcfg::STREAM_BUDGET_DEFAULT || !self.larp.budget_edit.is_empty();
            widgets::setting_row(
                ui,
                "Texture and geometry memory",
                "The game's budget for streamed data in MB. Lower it (for example 2000) when the graphics card's memory fills; \
                 a number at or above the game's own (6236 as Series X, 3977 as Series S) changes nothing.",
                |ui| {
                    let was_custom = custom;
                    if widgets::segmented(ui, &mut custom, &[(false, "Game's own"), (true, "Custom")]) && was_custom {
                        self.larp.budget_edit.clear();
                        write = Some(("stream_budget", larpcfg::STREAM_BUDGET_DEFAULT.to_owned()));
                    }
                    if custom {
                        let edit = ui.add(TextEdit::singleline(&mut self.larp.budget_edit).hint_text("MB").desired_width(70.0).margin(Margin::symmetric(10, 7)));
                        let typed = self.larp.budget_edit.trim().to_owned();
                        if edit.lost_focus() && typed != on_disk && !typed.is_empty() {
                            write = Some(("stream_budget", typed));
                        }
                        if !was_custom {
                            edit.request_focus();
                        }
                    }
                },
            );
        });
        self.file_footer(ui, &larpcfg::options_path(larp_dir));
        if let Some((key, value)) = write {
            match larpcfg::set_option(larp_dir, key, &value) {
                Ok(()) => self.note(Tone::Info, format!("options.ini: {key} = {value}")),
                Err(e) => {
                    self.larp.budget_on_disk.clear(); // show the file's value again
                    self.note(Tone::Error, e.to_string());
                }
            }
            self.refresh();
        }
    }

    fn larp_game(&mut self, ui: &mut Ui, running: bool) {
        if self.larp.settings.is_empty() {
            widgets::notice(ui, theme::muted(), "No data\\<id>\\settings.ini was found in the LarpCity folder. LarpCity writes that file itself; this page only changes keys that are already in it.");
            return;
        }
        if running {
            widgets::notice(ui, theme::warn(), "LarpCity is running and writes this file itself when you change something in its F10 menu. Change settings there while the game runs; this page is locked until it is closed.");
        }
        if self.larp.settings.len() > 1 {
            let names: Vec<String> =
                self.larp.settings.iter().map(|(p, _)| p.parent().and_then(|d| d.file_name()).unwrap_or_default().to_string_lossy().into_owned()).collect();
            ui.horizontal(|ui| {
                widgets::muted(ui, "Settings of");
                egui::ComboBox::from_id_salt("larp-settings-file").selected_text(names[self.larp.selected].clone()).show_ui(ui, |ui| {
                    for (n, name) in names.iter().enumerate() {
                        ui.selectable_value(&mut self.larp.selected, n, name);
                    }
                });
            });
        }
        let (path, doc) = self.larp.settings[self.larp.selected].clone();
        let changed = doc.items.iter().filter(|i| i.value != "default").count();
        widgets::muted(ui, &format!("{} settings, {changed} changed from \"default\". \"default\" leaves the game's own value.", doc.items.len()));

        let needle = self.larp.filter.trim().to_lowercase();
        let mut write: Option<(String, String, String)> = None;
        let mut shown = 0;
        for section in &doc.sections {
            let rows: Vec<&larpcfg::Item> = doc
                .items
                .iter()
                .filter(|i| i.section == section.name)
                .filter(|i| needle.is_empty() || [&i.title, &i.key, &i.description].iter().any(|t| t.to_lowercase().contains(&needle)))
                .collect();
            if rows.is_empty() {
                continue;
            }
            shown += rows.len();
            ui.add_space(8.0);
            widgets::section_title(ui, &section_heading(&section.name));
            if !section.description.is_empty() {
                widgets::muted(ui, &section.description);
            }
            widgets::card(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 12.0;
                for (n, item) in rows.into_iter().enumerate() {
                    if n > 0 {
                        widgets::hairline(ui);
                    }
                    let help = [item.description.as_str(), item.effect.as_str()].iter().filter(|t| !t.is_empty()).copied().collect::<Vec<_>>().join(" ");
                    widgets::setting_row(ui, &item.title, &help, |ui| {
                        ui.add_enabled_ui(!running && (item.free_text || !item.values.is_empty()), |ui| {
                            if item.free_text {
                                let text = self.larp.free_edits.entry(format!("{}/{}", item.section, item.key)).or_insert_with(|| item.value.clone());
                                let edit = ui.add(TextEdit::singleline(text).desired_width(220.0).margin(Margin::symmetric(10, 6)));
                                if edit.lost_focus() && text.trim() != item.value && !text.trim().is_empty() {
                                    write = Some((item.section.clone(), item.key.clone(), text.trim().to_owned()));
                                }
                                return;
                            }
                            egui::ComboBox::from_id_salt(("larp-setting", &item.section, &item.key)).width(170.0).selected_text(item.value.clone()).show_ui(ui, |ui| {
                                for value in &item.values {
                                    if ui.selectable_label(*value == item.value, value).clicked() && *value != item.value {
                                        write = Some((item.section.clone(), item.key.clone(), value.clone()));
                                    }
                                }
                            });
                        });
                    });
                }
            });
        }
        if shown == 0 {
            widgets::muted(ui, "No setting matches the search.");
        }
        self.file_footer(ui, &path);
        if let Some((section, key, value)) = write {
            match larpcfg::set_in_file(&path, &section, &key, &value) {
                Ok(()) => self.note(Tone::Info, format!("settings.ini: {key} = {value}")),
                Err(e) => self.note(Tone::Error, format!("settings.ini: {e}")),
            }
            self.larp.free_edits.clear();
            self.refresh();
        }
    }

    fn larp_controls(&mut self, ui: &mut Ui, larp_dir: &Path, running: bool) {
        let path = larpcfg::controls_path(larp_dir);
        let Some(doc) = self.larp.controls.clone() else {
            widgets::card(ui, |ui| {
                widgets::section_title(ui, "No controls.ini");
                widgets::muted(ui, "Without this file LarpCity uses the key layout chosen in its F10 menu. A controls.ini in the LarpCity folder sets your own keys.");
                ui.add_space(4.0);
                if widgets::button(ui, "Create it from controls.example.ini", ButtonKind::Primary, self.larp.has_example, 0.0).clicked() {
                    // Never over an existing file: `path` did not load, but it may still exist.
                    let made = if path.exists() {
                        Err(std::io::Error::new(std::io::ErrorKind::AlreadyExists, "controls.ini exists but could not be read"))
                    } else {
                        std::fs::copy(larpcfg::controls_example_path(larp_dir), &path).map(|_| ())
                    };
                    match made {
                        Ok(()) => self.note(Tone::Good, "Created controls.ini from the example."),
                        Err(e) => self.note(Tone::Error, format!("controls.ini: {e}")),
                    }
                    self.refresh();
                }
                if !self.larp.has_example {
                    widgets::muted(ui, "controls.example.ini is not in the LarpCity folder.");
                }
            });
            return;
        };
        if running {
            widgets::notice(ui, theme::warn(), "LarpCity is running. A change here applies at the next start.");
        }
        widgets::muted(ui, "Key names are LarpCity's own, as in controls.example.ini: W, SPACE, MOUSE4, several keys separated by commas, or none. Lines that are commented out in the file are not listed.");
        let mut write: Option<(String, String)> = None;
        widgets::card(ui, |ui| {
            ui.spacing_mut().item_spacing.y = 6.0;
            for (n, item) in doc.items.iter().enumerate() {
                let Some(text) = self.larp.control_edits.get_mut(n) else { break };
                ui.horizontal(|ui| {
                    ui.with_layout(UiLayout::right_to_left(Align::Center), |ui| {
                        let edit = ui.add(TextEdit::singleline(text).desired_width(260.0).margin(Margin::symmetric(10, 6)));
                        if edit.lost_focus() && text.trim() != item.value {
                            write = Some((item.key.clone(), text.trim().to_owned()));
                        }
                        ui.with_layout(UiLayout::left_to_right(Align::Center), |ui| {
                            ui.label(RichText::new(&item.key).font(theme::mono(13.0)).color(theme::text()));
                        });
                    });
                });
            }
        });
        self.file_footer(ui, &path);
        if let Some((key, value)) = write {
            match larpcfg::set_in_file(&path, "", &key, &value) {
                Ok(()) => self.note(Tone::Info, format!("controls.ini: {key} = {value}")),
                Err(e) => {
                    self.larp.controls_stamp = None; // show the file's values again
                    self.note(Tone::Error, format!("controls.ini: {e}"));
                }
            }
            self.refresh();
        }
    }
}

fn mod_row(ui: &mut Ui, index: usize, entry: &ModEntry, actions: &mut Vec<RowAction>) {
    ui.horizontal(|ui| {
        ui.vertical(|ui| {
            ui.spacing_mut().item_spacing.y = 2.0;
            let color = if entry.enabled { theme::text() } else { theme::muted() };
            ui.label(RichText::new(&entry.name).font(theme::heading(14.5)).color(color));
            let detail = format!("{}  ·  {}  ·  {}", entry.location, fmt_size(entry.size), fmt_age(entry.modified));
            ui.label(RichText::new(detail).font(theme::body(12.5)).color(theme::faint()));
        });
        ui.with_layout(UiLayout::right_to_left(Align::Center), |ui| {
            let mut on = entry.enabled;
            if widgets::toggle(ui, &mut on).changed() {
                actions.push(RowAction::Toggle(index, on));
            }
            ui.add_space(6.0);
            if widgets::button(ui, "Show in folder", ButtonKind::Ghost, true, 0.0).clicked() {
                actions.push(RowAction::Reveal(index));
            }
        });
    });
}

fn package_row(ui: &mut Ui, index: usize, p: &Package, actions: &mut Vec<RowAction>) {
    let wrapped = |ui: &mut Ui, text: String, size: f32, color: Color32| {
        ui.add(egui::Label::new(RichText::new(text).font(theme::body(size)).color(color)).wrap());
    };
    ui.horizontal(|ui| {
        ui.vertical(|ui| {
            ui.set_max_width((ui.available_width() - 210.0).max(160.0));
            ui.spacing_mut().item_spacing.y = 2.0;
            let color = if p.enabled { theme::text() } else { theme::muted() };
            match &p.manifest {
                Ok(m) => {
                    ui.horizontal(|ui| {
                        ui.label(RichText::new(&m.name).font(theme::heading(14.5)).color(color));
                        ui.label(RichText::new(&m.version).font(theme::body(12.5)).color(theme::faint()));
                    });
                    let mut kinds: Vec<&str> = m.components.iter().map(|c| c.kind.as_str()).collect();
                    kinds.dedup();
                    let mut detail = format!("{}  ·  by {}  ·  {}", m.id, m.authors.join(", "), kinds.join(", "));
                    if m.settings > 0 {
                        detail.push_str(&format!("  ·  {} settings", m.settings));
                    }
                    wrapped(ui, detail, 12.5, theme::faint());
                    if !m.description.is_empty() {
                        wrapped(ui, m.description.clone(), 13.0, theme::muted());
                    }
                }
                Err(_) => {
                    ui.label(RichText::new(&p.folder).font(theme::heading(14.5)).color(color));
                }
            }
        });
        ui.with_layout(UiLayout::right_to_left(Align::Center), |ui| {
            let mut on = p.enabled;
            if widgets::toggle(ui, &mut on).changed() {
                actions.push(RowAction::PackageToggle(index, on));
            }
            ui.add_space(6.0);
            if widgets::button(ui, "Open folder", ButtonKind::Ghost, true, 0.0).clicked() {
                actions.push(RowAction::PackageReveal(index));
            }
        });
    });
    match &p.manifest {
        Err(e) => wrapped(ui, format!("Not a valid package, will not load: {e}"), 12.5, theme::error()),
        Ok(_) if p.enabled => {
            for problem in &p.problems {
                wrapped(ui, format!("Will not load: {problem}"), 12.5, theme::warn());
            }
        }
        Ok(_) => {}
    }
}

/// A path text box with a Browse button. Returns true when the user committed a new value.
fn path_row(ui: &mut Ui, text: &mut String, hint: &str, folder: bool) -> bool {
    let mut committed = false;
    ui.horizontal(|ui| {
        let browse_width = 96.0;
        let edit = ui.add(
            TextEdit::singleline(text).hint_text(hint).desired_width((ui.available_width() - browse_width - 12.0).max(120.0)).margin(Margin::symmetric(10, 7)),
        );
        if edit.lost_focus() {
            committed = true;
        }
        if widgets::button(ui, "Browse", ButtonKind::Secondary, true, browse_width).clicked() {
            let dialog = rfd::FileDialog::new().set_title(hint);
            let picked = if folder { dialog.pick_folder() } else { dialog.add_filter("Program", &["exe"]).pick_file() };
            if let Some(path) = picked {
                *text = path.to_string_lossy().into_owned();
                committed = true;
            }
        }
    });
    committed
}

impl eframe::App for App {
    fn ui(&mut self, root: &mut Ui, _frame: &mut eframe::Frame) {
        let ctx = &root.ctx().clone();
        self.per_frame(ctx);
        self.sidebar(root);
        egui::CentralPanel::default().frame(Frame::new().fill(theme::bg()).inner_margin(Margin::symmetric(30, 24))).show(root, |ui| {
            // An id of its own for each page, so one page's scroll position is not reused by the next.
            let page = self.page;
            ui.push_id(page as u8, |ui| match page {
                Page::Mods => self.page_mods(ui),
                Page::Settings => self.page_settings(ui),
                Page::Log => self.page_log(ui),
                Page::Emulator => self.page_larp(ui),
                Page::Setup => self.page_setup(ui, ctx),
            });
        });
        self.replace_dialog(ctx);
        self.toasts(ctx);
        self.drop_hint(ctx);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn toggle_key_follows_the_runtimes_parsing() {
        assert_eq!(parse_toggle_vk("0x2D"), 0x2D);
        assert_eq!(parse_toggle_vk(" 0X79 "), 0x79);
        assert_eq!(parse_toggle_vk("45"), 45);
        assert_eq!(parse_toggle_vk("010"), 8);
        assert_eq!(parse_toggle_vk("0"), 0x2D);
        assert_eq!(parse_toggle_vk("0xFF"), 0x2D);
        assert_eq!(parse_toggle_vk("insert"), 0x2D);
        assert_eq!(menu_key_name(0x2D), "Insert");
        assert_eq!(menu_key_name(0x41), "key 0x41");
    }

    #[test]
    fn sizes_and_ages_read_well() {
        assert_eq!(fmt_size(512), "512 B");
        assert_eq!(fmt_size(2048), "2.0 KB");
        assert_eq!(fmt_size(3 << 20), "3.0 MB");
        assert_eq!(fmt_age(None), "changed just now");
        let ago = |secs| Some(SystemTime::now() - Duration::from_secs(secs));
        assert_eq!(fmt_age(ago(120)), "changed 2 min ago");
        assert_eq!(fmt_age(ago(7200)), "changed 2 h ago");
        assert_eq!(fmt_age(ago(3 * 86_400)), "changed 3 d ago");
    }
}
