//! 8Ball (g6loader.exe): desktop mod loader for the gta6mod runtime under LarpCity.
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod app;
mod config;
mod deploy;
mod game;
mod host;
mod ini;
mod larpcfg;
mod logtail;
mod mods;
mod package;
mod pe;
mod theme;
mod widgets;

use std::ffi::OsString;
use std::path::PathBuf;

use eframe::egui;

/// Command-line options: `--config <file>` (settings file instead of `%APPDATA%\g6loader\g6loader.ini`) and
/// `--page mods|settings|log|larp|setup` (page shown at start).
#[derive(Debug, Default, PartialEq, Eq)]
pub struct StartOptions {
    pub config: Option<PathBuf>,
    pub page: Option<String>,
}

fn parse_args(args: impl IntoIterator<Item = OsString>) -> Result<StartOptions, String> {
    let mut opts = StartOptions::default();
    let mut it = args.into_iter();
    while let Some(arg) = it.next() {
        match arg.to_str() {
            Some("--config") => opts.config = Some(PathBuf::from(it.next().ok_or("--config needs a file path")?)),
            Some("--page") => {
                let page = it.next().and_then(|p| p.into_string().ok()).ok_or("--page needs a page name")?;
                if !["mods", "settings", "log", "larp", "setup"].contains(&page.as_str()) {
                    return Err(format!("--page: unknown page '{page}' (mods, settings, log, larp, setup)"));
                }
                opts.page = Some(page);
            }
            _ => return Err(format!("unknown argument '{}'", arg.to_string_lossy())),
        }
    }
    if opts.config.as_ref().is_some_and(|c| !c.is_absolute()) {
        return Err("--config must be an absolute path".into());
    }
    Ok(opts)
}

fn main() -> eframe::Result {
    let opts = match parse_args(std::env::args_os().skip(1)) {
        Ok(o) => o,
        Err(e) => {
            eprintln!("g6loader: {e}");
            std::process::exit(2);
        }
    };
    // The same picture as the exe's icon (assets/icon.ico, embedded by build.rs).
    let icon = eframe::icon_data::from_png_bytes(include_bytes!("../assets/icon-256.png")).expect("assets/icon-256.png is a valid PNG");
    let native = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_title(app::APP_TITLE)
            .with_icon(icon)
            .with_inner_size([1120.0, 720.0])
            .with_min_inner_size([920.0, 580.0])
            .with_drag_and_drop(true),
        ..Default::default()
    };
    eframe::run_native("g6loader", native, Box::new(move |cc| Ok(Box::new(app::App::new(cc, opts)))))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn args(list: &[&str]) -> Result<StartOptions, String> {
        parse_args(list.iter().map(OsString::from))
    }

    #[test]
    fn parses_the_two_options_and_refuses_the_rest() {
        assert_eq!(args(&[]), Ok(StartOptions::default()));
        let o = args(&["--config", r"C:\x\g6.ini", "--page", "log"]).unwrap();
        assert_eq!((o.config, o.page.as_deref()), (Some(PathBuf::from(r"C:\x\g6.ini")), Some("log")));
        assert!(args(&["--config"]).is_err());
        assert!(args(&["--config", "relative.ini"]).is_err());
        assert!(args(&["--page", "home"]).is_err());
        assert!(args(&["--verbose"]).is_err());
    }
}
