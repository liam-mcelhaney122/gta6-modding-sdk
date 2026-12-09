//! g6menu: viewer for GTA VI fwui menu files (`.zmt`, RBF0 binary XML).
//!
//! ```text
//! g6menu [FILE]             open the window, with FILE loaded when given
//! g6menu --xml FILE OUT     write FILE as readable XML to OUT, no window
//! g6menu --check FILE...    read each file and write it back in memory; exit code 1 when any differs
//! ```
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod app;
mod rbf;
mod view;

use std::ffi::OsString;
use std::path::{Path, PathBuf};

use eframe::egui;

/// Largest file the viewer reads (the largest ui_content row of build 1.0.2.1 is 2,372,401 bytes).
pub const MAX_FILE_BYTES: u64 = 64 * 1024 * 1024;

#[derive(Debug, PartialEq, Eq)]
enum Command {
    Window(Option<PathBuf>),
    Xml { input: PathBuf, output: PathBuf },
    Check(Vec<PathBuf>),
}

fn parse_args(args: impl IntoIterator<Item = OsString>) -> Result<Command, String> {
    let args: Vec<OsString> = args.into_iter().collect();
    match args.first().and_then(|a| a.to_str()) {
        None if args.is_empty() => Ok(Command::Window(None)),
        Some("--xml") => match &args[1..] {
            [input, output] => Ok(Command::Xml { input: input.into(), output: output.into() }),
            _ => Err("--xml needs an input file and an output file".into()),
        },
        Some("--check") if args.len() > 1 => Ok(Command::Check(args[1..].iter().map(PathBuf::from).collect())),
        Some("--check") => Err("--check needs at least one file".into()),
        Some(a) if a.starts_with("--") => Err(format!("unknown option '{a}'")),
        _ if args.len() == 1 => Ok(Command::Window(Some(PathBuf::from(&args[0])))),
        _ => Err("only one file can be opened".into()),
    }
}

/// The file's bytes, refused above [`MAX_FILE_BYTES`].
pub fn read_file(path: &Path) -> Result<Vec<u8>, String> {
    let meta = std::fs::metadata(path).map_err(|e| e.to_string())?;
    if !meta.is_file() {
        return Err("not a file".into());
    }
    if meta.len() > MAX_FILE_BYTES {
        return Err(format!("{} bytes: larger than the {MAX_FILE_BYTES}-byte limit", meta.len()));
    }
    std::fs::read(path).map_err(|e| e.to_string())
}

fn run_xml(input: &Path, output: &Path) -> Result<(), String> {
    let bytes = read_file(input).map_err(|e| format!("{}: {e}", input.display()))?;
    let doc = rbf::parse(&bytes).map_err(|e| format!("{}: {e}", input.display()))?;
    std::fs::write(output, rbf::to_xml(&doc)).map_err(|e| format!("{}: {e}", output.display()))
}

fn run_check(files: &[PathBuf]) -> bool {
    let mut bad = 0;
    for path in files {
        let result = read_file(path).and_then(|bytes| {
            let doc = rbf::parse(&bytes).map_err(|e| e.to_string())?;
            let again = rbf::write(&doc).map_err(|e| e.to_string())?;
            if again == bytes { Ok(()) } else { Err("written bytes differ".into()) }
        });
        if let Err(e) = result {
            println!("{}: {e}", path.display());
            bad += 1;
        }
    }
    println!("files={} identical={} different={bad}", files.len(), files.len() - bad);
    bad == 0
}

fn main() -> eframe::Result {
    let start = match parse_args(std::env::args_os().skip(1)) {
        Ok(Command::Window(file)) => file,
        Ok(Command::Xml { input, output }) => match run_xml(&input, &output) {
            Ok(()) => std::process::exit(0),
            Err(e) => {
                eprintln!("g6menu: {e}");
                std::process::exit(1);
            }
        },
        Ok(Command::Check(files)) => std::process::exit(if run_check(&files) { 0 } else { 1 }),
        Err(e) => {
            eprintln!("g6menu: {e}");
            std::process::exit(2);
        }
    };
    let native = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_title(app::APP_TITLE)
            .with_inner_size([1280.0, 800.0])
            .with_min_inner_size([760.0, 480.0])
            .with_drag_and_drop(true),
        ..Default::default()
    };
    eframe::run_native("g6menu", native, Box::new(move |cc| Ok(Box::new(app::App::new(cc, start)))))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn args(list: &[&str]) -> Result<Command, String> {
        parse_args(list.iter().map(OsString::from))
    }

    #[test]
    fn parses_the_three_forms_and_refuses_the_rest() {
        assert_eq!(args(&[]), Ok(Command::Window(None)));
        assert_eq!(args(&["a.zmt"]), Ok(Command::Window(Some("a.zmt".into()))));
        assert_eq!(args(&["--xml", "a.zmt", "a.xml"]), Ok(Command::Xml { input: "a.zmt".into(), output: "a.xml".into() }));
        assert_eq!(args(&["--check", "a.zmt", "b.zmt"]), Ok(Command::Check(vec!["a.zmt".into(), "b.zmt".into()])));
        assert!(args(&["--xml", "a.zmt"]).is_err());
        assert!(args(&["--check"]).is_err());
        assert!(args(&["--verbose"]).is_err());
        assert!(args(&["a.zmt", "b.zmt"]).is_err());
    }
}
