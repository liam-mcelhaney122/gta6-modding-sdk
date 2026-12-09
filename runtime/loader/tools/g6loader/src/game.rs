//! The running game: finding the host process, starting it, and loading the runtime with g6inject.

use std::io::{self, BufRead, BufReader};
use std::os::windows::process::CommandExt;
use std::path::Path;
use std::process::{Command, Stdio};
use std::sync::mpsc::Sender;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
use windows_sys::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, MODULEENTRY32W, Module32FirstW, Module32NextW, PROCESSENTRY32W, Process32FirstW, Process32NextW, TH32CS_SNAPMODULE,
    TH32CS_SNAPPROCESS,
};

use crate::host::{self, Layout};

const CREATE_NEW_CONSOLE: u32 = 0x0000_0010;
const CREATE_NO_WINDOW: u32 = 0x0800_0000;

struct Snapshot(windows_sys::Win32::Foundation::HANDLE);
impl Snapshot {
    fn new(flags: u32, pid: u32) -> Option<Self> {
        // SAFETY: plain system call; the handle is closed in Drop.
        let h = unsafe { CreateToolhelp32Snapshot(flags, pid) };
        (h != INVALID_HANDLE_VALUE && !h.is_null()).then_some(Snapshot(h))
    }
}
impl Drop for Snapshot {
    fn drop(&mut self) {
        // SAFETY: the handle came from CreateToolhelp32Snapshot and is closed once.
        unsafe { CloseHandle(self.0) };
    }
}

fn wide_name(buf: &[u16]) -> String {
    let len = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
    String::from_utf16_lossy(&buf[..len])
}

/// Process ids of every running `exe_name` (file name, case-insensitive). `None` if the process list could not be read.
pub fn find_processes(exe_name: &str) -> Option<Vec<u32>> {
    let snap = Snapshot::new(TH32CS_SNAPPROCESS, 0)?;
    // SAFETY: zeroed POD with dwSize set, as the API requires.
    let mut entry: PROCESSENTRY32W = unsafe { std::mem::zeroed() };
    entry.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
    let mut pids = Vec::new();
    // SAFETY: valid snapshot handle and entry.
    let mut more = unsafe { Process32FirstW(snap.0, &mut entry) } != 0;
    while more {
        if wide_name(&entry.szExeFile).eq_ignore_ascii_case(exe_name) {
            pids.push(entry.th32ProcessID);
        }
        // SAFETY: as above.
        more = unsafe { Process32NextW(snap.0, &mut entry) } != 0;
    }
    Some(pids)
}

/// Whether process `pid` has a module named `module_name`. `None` when its module list cannot be read
/// (access denied, the process is exiting, or it is still starting).
pub fn module_loaded(pid: u32, module_name: &str) -> Option<bool> {
    let snap = Snapshot::new(TH32CS_SNAPMODULE, pid)?;
    // SAFETY: zeroed POD with dwSize set.
    let mut entry: MODULEENTRY32W = unsafe { std::mem::zeroed() };
    entry.dwSize = std::mem::size_of::<MODULEENTRY32W>() as u32;
    // SAFETY: valid snapshot handle and entry.
    let mut more = unsafe { Module32FirstW(snap.0, &mut entry) } != 0;
    while more {
        if wide_name(&entry.szModule).eq_ignore_ascii_case(module_name) {
            return Some(true);
        }
        // SAFETY: as above.
        more = unsafe { Module32NextW(snap.0, &mut entry) } != 0;
    }
    Some(false)
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct GameStatus {
    /// Running host processes. Empty = the game is not running.
    pub pids: Vec<u32>,
    /// For the first pid: `Some(true)` runtime DLL loaded, `Some(false)` not loaded, `None` unknown.
    pub runtime_loaded: Option<bool>,
}

impl GameStatus {
    pub fn running(&self) -> bool {
        !self.pids.is_empty()
    }
}

/// Polls the game's state while touching the game process as little as possible: the process list is read every
/// call, the game's module list at most every `MODULE_RECHECK`, and never again once the runtime was seen loaded
/// in that process (a DLL the runtime pins does not unload).
#[derive(Default)]
pub struct StatusPoller {
    checked: Option<(u32, Option<bool>, Instant)>,
}

const MODULE_RECHECK: Duration = Duration::from_secs(5);

impl StatusPoller {
    pub fn poll(&mut self) -> GameStatus {
        let pids = find_processes(host::HOST_EXE).unwrap_or_default();
        let Some(&pid) = pids.first() else {
            self.checked = None;
            return GameStatus::default();
        };
        let runtime_loaded = match self.checked {
            Some((p, Some(true), _)) if p == pid => Some(true),
            Some((p, last, at)) if p == pid && at.elapsed() < MODULE_RECHECK => last,
            _ => {
                let now = module_loaded(pid, host::RUNTIME_DLL);
                self.checked = Some((pid, now, Instant::now()));
                now
            }
        };
        GameStatus { pids, runtime_loaded }
    }
}

/// Starts a background thread that keeps the returned status current and calls `on_change` after each change.
pub fn watch_status(on_change: impl Fn() + Send + 'static) -> Arc<Mutex<GameStatus>> {
    let shared = Arc::new(Mutex::new(GameStatus::default()));
    let out = Arc::clone(&shared);
    std::thread::spawn(move || {
        let mut poller = StatusPoller::default();
        loop {
            let now = poller.poll();
            let changed = {
                let mut current = out.lock().unwrap_or_else(|e| e.into_inner());
                let changed = *current != now;
                *current = now;
                changed
            };
            if changed {
                on_change();
            }
            std::thread::sleep(Duration::from_millis(1500));
        }
    });
    shared
}

/// Starts the game the way the package's own shortcut does: `series-x.cmd` or `series-s.cmd` in a console window
/// of its own, with the package root as the working directory.
pub fn launch(layout: &Layout, series_s: bool) -> io::Result<()> {
    let script = layout.launch_script(series_s);
    if !script.is_file() {
        return Err(io::Error::new(io::ErrorKind::NotFound, format!("{} not found", script.display())));
    }
    Command::new("cmd.exe").arg("/c").arg(&script).current_dir(&layout.larp_dir).creation_flags(CREATE_NEW_CONSOLE).spawn().map(|_| ())
}

/// g6inject's documented exit codes (tools/inject/inject_core.hpp `exit_name`).
pub fn inject_exit_name(code: i32) -> &'static str {
    match code {
        0 => "ok",
        1 => "usage",
        2 => "dll-file",
        3 => "timeout",
        4 => "ambiguous",
        5 => "access-denied",
        6 => "arch-mismatch",
        7 => "already-loaded",
        8 => "process-exited",
        9 => "inject-failed",
        10 => "internal",
        _ => "?",
    }
}

/// The g6inject command line for this host (README "Loading under DexNom", with LarpCity's names).
pub fn inject_args(runtime_dll: &Path, timeout_ms: u32) -> Vec<String> {
    vec![
        "--dll".into(),
        runtime_dll.to_string_lossy().into_owned(),
        "--process".into(),
        host::HOST_EXE.into(),
        "--image-prefix".into(),
        host::HOST_IMAGE_PREFIX.into(),
        "--timeout-ms".into(),
        timeout_ms.to_string(),
    ]
}

/// Runs g6inject and waits for it. Every output line goes to `lines`. Returns its exit code.
pub fn run_injector(injector: &Path, runtime_dll: &Path, timeout_ms: u32, lines: &Sender<String>) -> io::Result<i32> {
    if !runtime_dll.is_absolute() {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "the runtime DLL path must be absolute"));
    }
    let mut child = Command::new(injector)
        .args(inject_args(runtime_dll, timeout_ms))
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .creation_flags(CREATE_NO_WINDOW)
        .spawn()?;
    let err = child.stderr.take();
    let err_lines = lines.clone();
    let err_reader = std::thread::spawn(move || {
        for line in err.into_iter().flat_map(|e| BufReader::new(e).lines().map_while(Result::ok)) {
            let _ = err_lines.send(line);
        }
    });
    for line in child.stdout.take().into_iter().flat_map(|o| BufReader::new(o).lines().map_while(Result::ok)) {
        let _ = lines.send(line);
    }
    let _ = err_reader.join();
    Ok(child.wait()?.code().unwrap_or(-1))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn this_test_process_is_found_and_has_kernel32() {
        let exe = std::env::current_exe().unwrap();
        let name = exe.file_name().unwrap().to_string_lossy().into_owned();
        let pids = find_processes(&name).expect("process list");
        assert!(pids.contains(&std::process::id()));
        assert_eq!(module_loaded(std::process::id(), "kernel32.dll"), Some(true));
        assert_eq!(module_loaded(std::process::id(), "no-such-module.dll"), Some(false));
        assert_eq!(find_processes("no-such-process-g6loader.exe"), Some(vec![]));
    }

    #[test]
    fn inject_args_name_the_host() {
        let args = inject_args(Path::new(r"C:\rt\gta6mod_runtime.dll"), 0);
        assert_eq!(args, ["--dll", r"C:\rt\gta6mod_runtime.dll", "--process", "larp.exe", "--image-prefix", "larp-image-", "--timeout-ms", "0"]);
        assert_eq!(inject_exit_name(7), "already-loaded");
    }
}
