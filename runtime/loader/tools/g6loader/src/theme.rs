//! Colours, fonts and the egui style. Two built-in themes; the colour functions below return the active one's.

use std::sync::Arc;
use std::sync::atomic::{AtomicU8, Ordering};

use eframe::egui::{self, Color32, CornerRadius, FontData, FontDefinitions, FontFamily, FontId, Stroke, TextStyle};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ThemeId {
    /// Deep purple with pink and orange, after a sunset skyline: lavender sky, pink horizon, orange glow.
    Sunset,
    /// Neutral near-black with a green accent.
    Midnight,
}

impl ThemeId {
    pub const ALL: [(ThemeId, &'static str); 2] = [(ThemeId::Sunset, "Sunset"), (ThemeId::Midnight, "Midnight")];
    pub fn config_value(self) -> &'static str {
        match self {
            ThemeId::Sunset => "sunset",
            ThemeId::Midnight => "midnight",
        }
    }
    /// Unknown or missing values give the default theme.
    pub fn from_config(value: &str) -> ThemeId {
        if value.trim().eq_ignore_ascii_case("midnight") { ThemeId::Midnight } else { ThemeId::Sunset }
    }
}

pub struct Palette {
    pub bg: Color32,
    /// The sidebar runs from `sidebar` at the top through `sidebar_mid` to `sidebar_bottom`.
    pub sidebar: Color32,
    pub sidebar_mid: Color32,
    pub sidebar_bottom: Color32,
    pub card: Color32,
    pub card_hover: Color32,
    pub field: Color32,
    pub border: Color32,
    pub text: Color32,
    pub muted: Color32,
    pub faint: Color32,
    pub accent: Color32,
    pub accent_hover: Color32,
    pub on_accent: Color32,
    pub warn: Color32,
    pub error: Color32,
    pub toggle_off: Color32,
    pub widget_hover: Color32,
    pub widget_active: Color32,
}

const fn rgb(hex: u32) -> Color32 {
    Color32::from_rgb((hex >> 16) as u8, (hex >> 8) as u8, hex as u8)
}

static SUNSET: Palette = Palette {
    bg: rgb(0x1A1130),
    sidebar: rgb(0x2A1A4A),
    sidebar_mid: rgb(0x4A2462),
    sidebar_bottom: rgb(0x8A3F66),
    card: rgb(0x261A42),
    card_hover: rgb(0x33235A),
    field: rgb(0x150D28),
    border: rgb(0x46327A),
    text: rgb(0xFDF1F4),
    muted: rgb(0xCDB4E0),
    faint: rgb(0x9A82BC),
    accent: rgb(0xFFA77F),
    accent_hover: rgb(0xFFC29E),
    on_accent: rgb(0x3A1238),
    warn: rgb(0xFFD592),
    error: rgb(0xFF7A9C),
    toggle_off: rgb(0x4D3A7C),
    widget_hover: rgb(0x40296C),
    widget_active: rgb(0x4C3180),
};

static MIDNIGHT: Palette = Palette {
    bg: rgb(0x0E1014),
    sidebar: rgb(0x12151A),
    sidebar_mid: rgb(0x12151A),
    sidebar_bottom: rgb(0x12151A),
    card: rgb(0x181B22),
    card_hover: rgb(0x1E222B),
    field: rgb(0x101318),
    border: rgb(0x272B35),
    text: rgb(0xE7E9EE),
    muted: rgb(0x8A92A0),
    faint: rgb(0x6E7684),
    accent: rgb(0x4ADE9A),
    accent_hover: rgb(0x6BE8AE),
    on_accent: rgb(0x061A11),
    warn: rgb(0xF2B84B),
    error: rgb(0xF26D6D),
    toggle_off: rgb(0x343945),
    widget_hover: rgb(0x2A2F3B),
    widget_active: rgb(0x313745),
};

static CURRENT: AtomicU8 = AtomicU8::new(0);

pub fn current() -> ThemeId {
    if CURRENT.load(Ordering::Relaxed) == 1 { ThemeId::Midnight } else { ThemeId::Sunset }
}

pub fn palette() -> &'static Palette {
    match current() {
        ThemeId::Sunset => &SUNSET,
        ThemeId::Midnight => &MIDNIGHT,
    }
}

pub fn bg() -> Color32 {
    palette().bg
}
pub fn sidebar() -> Color32 {
    palette().sidebar
}
pub fn card() -> Color32 {
    palette().card
}
pub fn card_hover() -> Color32 {
    palette().card_hover
}
pub fn field() -> Color32 {
    palette().field
}
pub fn border() -> Color32 {
    palette().border
}
pub fn text() -> Color32 {
    palette().text
}
pub fn muted() -> Color32 {
    palette().muted
}
pub fn faint() -> Color32 {
    palette().faint
}
pub fn accent() -> Color32 {
    palette().accent
}
pub fn accent_hover() -> Color32 {
    palette().accent_hover
}
pub fn on_accent() -> Color32 {
    palette().on_accent
}
pub fn warn() -> Color32 {
    palette().warn
}
pub fn error() -> Color32 {
    palette().error
}
pub fn toggle_off() -> Color32 {
    palette().toggle_off
}

pub const RADIUS: u8 = 10;
pub const RADIUS_SMALL: u8 = 7;

/// Font family for headings and emphasis (Segoe UI Semibold when available, else the body font).
pub fn semibold() -> FontFamily {
    FontFamily::Name("semibold".into())
}
pub fn heading(size: f32) -> FontId {
    FontId::new(size, semibold())
}
pub fn body(size: f32) -> FontId {
    FontId::proportional(size)
}
pub fn mono(size: f32) -> FontId {
    FontId::monospace(size)
}

fn windows_font(file: &str) -> Option<Vec<u8>> {
    let root = std::env::var_os("SystemRoot")?;
    std::fs::read(std::path::Path::new(&root).join("Fonts").join(file)).ok()
}

/// Uses the fonts Windows ships (Segoe UI, Cascadia Mono or Consolas) in front of egui's built-in ones, which
/// stay as the fallback for missing glyphs and for a system without these files.
fn install_fonts(ctx: &egui::Context) {
    let mut fonts = FontDefinitions::default();
    let default_prop = fonts.families.get(&FontFamily::Proportional).cloned().unwrap_or_default();
    let add = |fonts: &mut FontDefinitions, key: &str, file: &str| -> bool {
        match windows_font(file) {
            Some(bytes) => {
                fonts.font_data.insert(key.to_owned(), Arc::new(FontData::from_owned(bytes)));
                true
            }
            None => false,
        }
    };
    if add(&mut fonts, "ui", "segoeui.ttf") {
        fonts.families.entry(FontFamily::Proportional).or_default().insert(0, "ui".to_owned());
    }
    let mut semi = fonts.families.get(&FontFamily::Proportional).cloned().unwrap_or(default_prop);
    if add(&mut fonts, "ui-semibold", "seguisb.ttf") {
        semi.insert(0, "ui-semibold".to_owned());
    }
    fonts.families.insert(semibold(), semi);
    for file in ["CascadiaMono.ttf", "consola.ttf"] {
        if add(&mut fonts, "ui-mono", file) {
            fonts.families.entry(FontFamily::Monospace).or_default().insert(0, "ui-mono".to_owned());
            break;
        }
    }
    ctx.set_fonts(fonts);
}

/// Once at start: fonts, then the style of `theme`.
pub fn apply(ctx: &egui::Context, theme: ThemeId) {
    install_fonts(ctx);
    ctx.set_theme(egui::Theme::Dark);
    set(ctx, theme);
}

/// Switches the active theme and restyles egui's own widgets to match.
pub fn set(ctx: &egui::Context, theme: ThemeId) {
    CURRENT.store(if theme == ThemeId::Midnight { 1 } else { 0 }, Ordering::Relaxed);
    let p = palette();
    ctx.style_mut_of(egui::Theme::Dark, |style| {
        style.text_styles = [
            (TextStyle::Heading, heading(22.0)),
            (TextStyle::Body, body(14.0)),
            (TextStyle::Button, body(14.0)),
            (TextStyle::Small, body(12.0)),
            (TextStyle::Monospace, mono(12.5)),
        ]
        .into();
        style.spacing.item_spacing = egui::vec2(8.0, 8.0);
        style.spacing.button_padding = egui::vec2(14.0, 7.0);
        style.spacing.interact_size.y = 32.0;
        style.spacing.scroll.bar_width = 8.0;

        let v = &mut style.visuals;
        v.dark_mode = true;
        v.override_text_color = Some(p.text);
        v.panel_fill = p.bg;
        v.window_fill = p.card;
        v.window_stroke = Stroke::new(1.0, p.border);
        v.window_corner_radius = CornerRadius::same(RADIUS + 2);
        v.menu_corner_radius = CornerRadius::same(RADIUS);
        v.extreme_bg_color = p.field;
        v.faint_bg_color = p.card;
        v.hyperlink_color = p.accent;
        v.selection.bg_fill = p.accent.gamma_multiply(0.35);
        v.selection.stroke = Stroke::new(1.0, p.accent);
        v.warn_fg_color = p.warn;
        v.error_fg_color = p.error;

        let radius = CornerRadius::same(RADIUS_SMALL);
        let w = &mut v.widgets;
        w.noninteractive.bg_fill = p.card;
        w.noninteractive.bg_stroke = Stroke::new(1.0, p.border);
        w.noninteractive.fg_stroke = Stroke::new(1.0, p.text);
        w.noninteractive.corner_radius = radius;
        w.inactive.bg_fill = p.card_hover;
        w.inactive.weak_bg_fill = p.card_hover;
        w.inactive.bg_stroke = Stroke::new(1.0, p.border);
        w.inactive.fg_stroke = Stroke::new(1.0, p.text);
        w.inactive.corner_radius = radius;
        w.hovered.bg_fill = p.widget_hover;
        w.hovered.weak_bg_fill = p.widget_hover;
        w.hovered.bg_stroke = Stroke::new(1.0, p.faint);
        w.hovered.fg_stroke = Stroke::new(1.0, p.text);
        w.hovered.corner_radius = radius;
        w.hovered.expansion = 0.0;
        w.active.bg_fill = p.widget_active;
        w.active.weak_bg_fill = p.widget_active;
        w.active.bg_stroke = Stroke::new(1.0, p.accent);
        w.active.fg_stroke = Stroke::new(1.0, p.text);
        w.active.corner_radius = radius;
        w.active.expansion = 0.0;
        w.open = w.hovered;
    });
}

/// Paints the sidebar's top-to-bottom colour run over `rect`.
pub fn paint_sidebar(painter: &egui::Painter, rect: egui::Rect) {
    let p = palette();
    if p.sidebar == p.sidebar_bottom {
        return;
    }
    // The warm colours stay near the bottom: two thirds of the height is the top-to-middle run.
    let mid_y = rect.top() + rect.height() * 0.66;
    let mut mesh = egui::Mesh::default();
    for (y, color) in [(rect.top(), p.sidebar), (mid_y, p.sidebar_mid), (rect.bottom(), p.sidebar_bottom)] {
        mesh.colored_vertex(egui::pos2(rect.left(), y), color);
        mesh.colored_vertex(egui::pos2(rect.right(), y), color);
    }
    for row in 0..2u32 {
        let i = row * 2;
        mesh.add_triangle(i, i + 1, i + 2);
        mesh.add_triangle(i + 1, i + 2, i + 3);
    }
    painter.add(egui::Shape::mesh(mesh));
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn config_values_round_trip_and_unknown_gives_the_default() {
        for (id, _) in ThemeId::ALL {
            assert_eq!(ThemeId::from_config(id.config_value()), id);
        }
        assert_eq!(ThemeId::from_config(""), ThemeId::Sunset);
        assert_eq!(ThemeId::from_config(" MIDNIGHT "), ThemeId::Midnight);
    }

    /// WCAG contrast ratio of two opaque colours.
    fn contrast(a: Color32, b: Color32) -> f32 {
        let lum = |c: Color32| {
            let ch = |v: u8| {
                let s = v as f32 / 255.0;
                if s <= 0.03928 { s / 12.92 } else { ((s + 0.055) / 1.055).powf(2.4) }
            };
            0.2126 * ch(c.r()) + 0.7152 * ch(c.g()) + 0.0722 * ch(c.b())
        };
        let (x, y) = (lum(a), lum(b));
        (x.max(y) + 0.05) / (x.min(y) + 0.05)
    }

    #[test]
    fn text_is_readable_on_every_surface_of_both_themes() {
        for p in [&SUNSET, &MIDNIGHT] {
            for surface in [p.bg, p.sidebar, p.sidebar_mid, p.sidebar_bottom, p.card, p.card_hover, p.field] {
                assert!(contrast(p.text, surface) >= 4.5, "text on {surface:?}: {}", contrast(p.text, surface));
            }
            for surface in [p.bg, p.card, p.field] {
                assert!(contrast(p.muted, surface) >= 4.5, "muted on {surface:?}: {}", contrast(p.muted, surface));
                assert!(contrast(p.faint, surface) >= 3.0, "faint on {surface:?}: {}", contrast(p.faint, surface));
                assert!(contrast(p.accent, surface) >= 4.5, "accent on {surface:?}");
            }
            assert!(contrast(p.on_accent, p.accent) >= 4.5, "label on the accent button");
        }
    }
}
