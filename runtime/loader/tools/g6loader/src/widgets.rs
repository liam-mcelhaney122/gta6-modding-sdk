//! Small custom controls drawn with the painter, so they look the same everywhere in the app.

use eframe::egui::{self, Align2, Color32, CornerRadius, Frame, Margin, Response, RichText, Sense, Stroke, StrokeKind, Ui, Vec2};

use crate::theme;

/// A rounded panel that groups related content.
pub fn card<R>(ui: &mut Ui, add: impl FnOnce(&mut Ui) -> R) -> R {
    Frame::new()
        .fill(theme::card())
        .stroke(Stroke::new(1.0, theme::border()))
        .corner_radius(CornerRadius::same(theme::RADIUS))
        .inner_margin(Margin::same(16))
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            add(ui)
        })
        .inner
}

/// How far below the middle of its line box a font's capital letters sit. A line box has more room above the
/// letters than below, so text centred by its box looks low in a button; drawing it this much higher puts the
/// capital letters exactly in the middle.
fn cap_shift(ui: &Ui, font: &egui::FontId) -> f32 {
    let cap = ui.painter().layout_no_wrap("H".to_owned(), font.clone(), Color32::WHITE);
    cap.mesh_bounds.center().y - cap.size().y / 2.0
}

/// On/off switch. Returns the response; `changed()` is set when it was flipped.
pub fn toggle(ui: &mut Ui, on: &mut bool) -> Response {
    let size = Vec2::new(40.0, 22.0);
    let (rect, mut response) = ui.allocate_exact_size(size, Sense::click());
    if response.clicked() {
        *on = !*on;
        response.mark_changed();
    }
    if ui.is_rect_visible(rect) {
        let t = ui.ctx().animate_bool_responsive(response.id, *on);
        let track = lerp_color(theme::toggle_off(), theme::accent(), t);
        let track = if response.hovered() { track.gamma_multiply(1.12) } else { track };
        let radius = rect.height() / 2.0;
        ui.painter().rect_filled(rect, radius, track);
        let x = egui::lerp((rect.left() + radius)..=(rect.right() - radius), t);
        let knob = if *on { theme::on_accent() } else { theme::text() };
        ui.painter().circle_filled(egui::pos2(x, rect.center().y), radius - 3.5, knob);
    }
    response.on_hover_cursor(egui::CursorIcon::PointingHand)
}

fn lerp_color(a: Color32, b: Color32, t: f32) -> Color32 {
    let mix = |x: u8, y: u8| (x as f32 + (y as f32 - x as f32) * t).round() as u8;
    Color32::from_rgb(mix(a.r(), b.r()), mix(a.g(), b.g()), mix(a.b(), b.b()))
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum ButtonKind {
    Primary,
    Secondary,
    Ghost,
}

/// A button with the app's look. `min_width` 0 = fit the text.
pub fn button(ui: &mut Ui, text: &str, kind: ButtonKind, enabled: bool, min_width: f32) -> Response {
    let font = if kind == ButtonKind::Primary { theme::heading(14.0) } else { theme::body(14.0) };
    let shift = cap_shift(ui, &font);
    let galley = ui.painter().layout_no_wrap(text.to_owned(), font, theme::text());
    let size = Vec2::new((galley.size().x + 28.0).max(min_width), 34.0);
    let sense = if enabled { Sense::click() } else { Sense::hover() };
    let (rect, response) = ui.allocate_exact_size(size, sense);
    if ui.is_rect_visible(rect) {
        let hot = enabled && response.hovered();
        let (fill, stroke, text_color) = match kind {
            ButtonKind::Primary => (if hot { theme::accent_hover() } else { theme::accent() }, Stroke::NONE, theme::on_accent()),
            ButtonKind::Secondary => (if hot { theme::card_hover() } else { theme::card() }, Stroke::new(1.0, theme::border()), theme::text()),
            ButtonKind::Ghost => (if hot { theme::card_hover() } else { Color32::TRANSPARENT }, Stroke::NONE, theme::muted()),
        };
        let (fill, text_color) = if enabled { (fill, text_color) } else { (theme::toggle_off().gamma_multiply(0.6), theme::faint()) };
        let radius = CornerRadius::same(theme::RADIUS_SMALL);
        ui.painter().rect_filled(rect, radius, fill);
        if enabled && stroke != Stroke::NONE {
            ui.painter().rect_stroke(rect, radius, stroke, StrokeKind::Inside);
        }
        let pos = rect.center() - galley.size() / 2.0 - egui::vec2(0.0, shift);
        ui.painter().galley_with_override_text_color(pos, galley, text_color);
    }
    if enabled { response.on_hover_cursor(egui::CursorIcon::PointingHand) } else { response }
}

/// A row of mutually exclusive choices. Returns true when the selection changed.
pub fn segmented<T: PartialEq + Copy>(ui: &mut Ui, value: &mut T, options: &[(T, &str)]) -> bool {
    let mut changed = false;
    Frame::new()
        .fill(theme::field())
        .stroke(Stroke::new(1.0, theme::border()))
        .corner_radius(CornerRadius::same(theme::RADIUS_SMALL + 2))
        .inner_margin(Margin::same(3))
        .show(ui, |ui| {
            // Laid out left to right whatever the surrounding layout is (settings rows place controls right to left).
            let galleys: Vec<_> = options.iter().map(|(_, label)| ui.painter().layout_no_wrap((*label).to_owned(), theme::body(13.5), theme::text())).collect();
            let gap = 2.0;
            let shift = cap_shift(ui, &theme::body(13.5));
            let total: f32 = galleys.iter().map(|g| g.size().x + 26.0).sum::<f32>() + gap * galleys.len().saturating_sub(1) as f32;
            ui.allocate_ui_with_layout(Vec2::new(total, 28.0), egui::Layout::left_to_right(egui::Align::Center), |ui| {
                ui.spacing_mut().item_spacing.x = gap;
                for ((option, _), galley) in options.iter().zip(galleys) {
                    let selected = *value == *option;
                    let (rect, response) = ui.allocate_exact_size(Vec2::new(galley.size().x + 26.0, 28.0), Sense::click());
                    let fill = if selected {
                        theme::card_hover()
                    } else if response.hovered() {
                        theme::card()
                    } else {
                        Color32::TRANSPARENT
                    };
                    ui.painter().rect_filled(rect, CornerRadius::same(theme::RADIUS_SMALL), fill);
                    let color = if selected { theme::text() } else { theme::muted() };
                    ui.painter().galley_with_override_text_color(rect.center() - galley.size() / 2.0 - egui::vec2(0.0, shift), galley, color);
                    if response.on_hover_cursor(egui::CursorIcon::PointingHand).clicked() && !selected {
                        *value = *option;
                        changed = true;
                    }
                }
            });
        });
    changed
}

/// Sidebar navigation entry.
pub fn nav_item(ui: &mut Ui, label: &str, selected: bool, count: Option<usize>) -> Response {
    let (rect, response) = ui.allocate_exact_size(Vec2::new(ui.available_width(), 36.0), Sense::click());
    if ui.is_rect_visible(rect) {
        // Translucent, so the selection shows on the sidebar's colour run in every theme.
        let fill = if selected {
            Color32::from_white_alpha(26)
        } else if response.hovered() {
            Color32::from_white_alpha(12)
        } else {
            Color32::TRANSPARENT
        };
        ui.painter().rect_filled(rect, CornerRadius::same(theme::RADIUS_SMALL), fill);
        if selected {
            let bar = egui::Rect::from_min_size(rect.left_center() - egui::vec2(0.0, 8.0), egui::vec2(3.0, 16.0));
            ui.painter().rect_filled(bar, 1.5, theme::accent());
        }
        let (font, color) = if selected { (theme::heading(14.0), theme::text()) } else { (theme::body(14.0), theme::muted()) };
        let shift = cap_shift(ui, &font);
        ui.painter().text(rect.left_center() + egui::vec2(14.0, -shift), Align2::LEFT_CENTER, label, font, color);
        if let Some(n) = count {
            ui.painter().text(rect.right_center() - egui::vec2(12.0, cap_shift(ui, &theme::body(12.0))), Align2::RIGHT_CENTER, n.to_string(), theme::body(12.0), theme::faint());
        }
    }
    response.on_hover_cursor(egui::CursorIcon::PointingHand)
}

/// A small filled circle followed by text, for status lines.
pub fn status_line(ui: &mut Ui, color: Color32, text: &str) {
    ui.horizontal(|ui| {
        ui.spacing_mut().item_spacing.x = 8.0;
        ui.spacing_mut().interact_size.y = 18.0;
        let (rect, _) = ui.allocate_exact_size(Vec2::new(8.0, 18.0), Sense::hover());
        ui.painter().circle_filled(rect.center(), 4.0, color);
        ui.label(RichText::new(text).font(theme::body(13.0)).color(theme::text()));
    });
}

/// A tinted notice box.
pub fn notice(ui: &mut Ui, color: Color32, text: &str) {
    Frame::new()
        .fill(color.gamma_multiply(0.10))
        .stroke(Stroke::new(1.0, color.gamma_multiply(0.45)))
        .corner_radius(CornerRadius::same(theme::RADIUS_SMALL))
        .inner_margin(Margin::symmetric(12, 9))
        .show(ui, |ui| {
            ui.set_width(ui.available_width());
            ui.label(RichText::new(text).font(theme::body(13.0)).color(color));
        });
}

pub fn page_title(ui: &mut Ui, title: &str, subtitle: &str) {
    ui.label(RichText::new(title).font(theme::heading(24.0)).color(theme::text()));
    ui.add_space(-4.0);
    ui.label(RichText::new(subtitle).font(theme::body(13.5)).color(theme::muted()));
    ui.add_space(10.0);
}

pub fn section_title(ui: &mut Ui, text: &str) {
    ui.label(RichText::new(text).font(theme::heading(15.0)).color(theme::text()));
}

pub fn muted(ui: &mut Ui, text: &str) {
    ui.label(RichText::new(text).font(theme::body(12.5)).color(theme::muted()));
}

/// A thin horizontal line across the available width.
pub fn hairline(ui: &mut Ui) {
    let (rect, _) = ui.allocate_exact_size(Vec2::new(ui.available_width(), 1.0), Sense::hover());
    ui.painter().rect_filled(rect, 0.0, theme::border());
}

/// A settings row: title and explanation on the left, the control on the right.
pub fn setting_row(ui: &mut Ui, title: &str, help: &str, control: impl FnOnce(&mut Ui)) {
    ui.horizontal(|ui| {
        let control_width = 250.0;
        ui.vertical(|ui| {
            ui.set_width((ui.available_width() - control_width).max(160.0));
            ui.spacing_mut().item_spacing.y = 2.0;
            ui.label(RichText::new(title).font(theme::body(14.0)).color(theme::text()));
            if !help.is_empty() {
                ui.label(RichText::new(help).font(theme::body(12.5)).color(theme::muted()));
            }
        });
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), control);
    });
}
