// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The controls of the pages. All of them can be reached with the pad and show the focus the same way. A control made elsewhere (a
//! text field, a list) goes through `focusable`.

use super::look::{self, palette, CARD_RADIUS, RADIUS};
use eframe::egui::{self, pos2, Button, Color32, CornerRadius, Frame, Id, Margin, Response, RichText, Sense, Stroke, StrokeKind, TextureHandle, Ui, Vec2};

fn first_id() -> Id {
    Id::new("first control of the page")
}

/// Before a page is drawn.
pub(super) fn forget_first(ctx: &egui::Context) {
    ctx.data_mut(|d| d.remove::<Id>(first_id()));
}

/// Where the focus goes when a page opens: its first control that can be used.
pub(super) fn first(ctx: &egui::Context) -> Option<Id> {
    ctx.data(|d| d.get_temp(first_id()))
}

/// Draws the focus around a control and keeps it in sight while the pad moves through a long page. Returns what it was given.
pub fn focusable(ui: &Ui, response: Response) -> Response {
    focusable_round(ui, response, RADIUS)
}

/// The same for a control with corners of its own.
fn focusable_round(ui: &Ui, response: Response, radius: u8) -> Response {
    if response.enabled() {
        ui.data_mut(|d| *d.get_temp_mut_or_insert_with(first_id(), || response.id));
    }
    ring(ui, &response, radius);
    // egui's gained_focus() stays silent when the focus moved by an arrow or was given from outside
    let seen = Id::new("the control last scrolled to");
    if response.has_focus() && ui.data(|d| d.get_temp::<Id>(seen)) != Some(response.id) {
        ui.data_mut(|d| d.insert_temp(seen, response.id));
        ui.scroll_to_rect(response.rect.expand(24.0), None); // with its ring, and a little of what comes next
    }
    response
}

pub(super) fn ring(ui: &Ui, response: &Response, radius: u8) {
    if response.has_focus() {
        let stroke = Stroke::new(3.0_f32, palette(ui.ctx()).focus);
        ui.painter().rect_stroke(response.rect.expand(3.5), CornerRadius::same(radius + 3), stroke, StrokeKind::Middle);
    }
}

pub fn heading(ui: &mut Ui, text: &str) {
    let size = ui.text_style_height(&egui::TextStyle::Heading);
    ui.label(RichText::new(text).font(look::title(size)));
}

/// A sentence that explains; quieter than the rest.
pub fn note(ui: &mut Ui, text: &str) {
    ui.label(RichText::new(text).color(palette(ui.ctx()).muted));
}

pub fn button(ui: &mut Ui, text: &str) -> Response {
    button_if(ui, true, text)
}

pub fn button_if(ui: &mut Ui, enabled: bool, text: &str) -> Response {
    let response = ui.add_enabled(enabled, Button::new(text));
    focusable(ui, response)
}

/// The one thing a page is for; at most one on a page.
pub fn main_button(ui: &mut Ui, enabled: bool, text: &str) -> Response {
    let size = ui.spacing().interact_size.y * 1.35;
    chunky(ui, enabled, text, Vec2::new(size * 3.6, size))
}

/// The same for a page that is about nothing else: taller, and as wide as its card.
pub fn great_button(ui: &mut Ui, enabled: bool, text: &str) -> Response {
    let size = Vec2::new(ui.available_width(), ui.spacing().interact_size.y * 1.9);
    chunky(ui, enabled, text, size)
}

/// A thick button with a darker lower side.
fn chunky(ui: &mut Ui, enabled: bool, text: &str, size: Vec2) -> Response {
    const SIDE: f32 = 5.0;
    let p = palette(ui.ctx());
    let radius = (size.y * 0.36) as u8;
    let text = RichText::new(text).color(p.accent_ink).font(look::title(size.y * 0.42));
    // a button places its words as the layout says: a box of its own puts them in the middle
    let layout = egui::Layout::centered_and_justified(egui::Direction::LeftToRight);
    let button = Button::new(text).fill(p.accent).corner_radius(CornerRadius::same(radius));
    let side = ui.painter().add(egui::Shape::Noop);
    let response = ui.scope(|ui| {
        ui.spacing_mut().item_spacing.y = 0.0;
        let response = ui.allocate_ui_with_layout(size, layout, |ui| {
            let states = &mut ui.visuals_mut().widgets;
            (states.inactive.bg_stroke, states.active.bg_stroke) = (Stroke::NONE, Stroke::NONE);
            states.hovered.bg_stroke = Stroke::new(2.0_f32, p.ink);
            ui.add_enabled(enabled, button)
        }).inner;
        ui.add_space(SIDE);
        response
    }).inner;
    if enabled {
        let below = response.rect.with_max_y(response.rect.bottom() + SIDE);
        ui.painter().set(side, egui::Shape::rect_filled(below, CornerRadius::same(radius), p.accent_deep));
    }
    focusable_round(ui, response, radius)
}

/// A setting that is on or off.
pub fn switch(ui: &mut Ui, on: &mut bool, text: &str) -> Response {
    let response = ui.scope(|ui| {
        let states = &mut ui.visuals_mut().widgets;
        for state in [&mut states.inactive, &mut states.hovered, &mut states.active] {
            state.corner_radius = CornerRadius::same(6); // a box, not a dot
        }
        ui.checkbox(on, text)
    }).inner;
    focusable(ui, response)
}

/// One of a few choices, side by side: `for (choice, text) in ... { choose(ui, &mut value, choice, text); }`
pub fn choose<T: PartialEq>(ui: &mut Ui, value: &mut T, choice: T, text: &str) -> Response {
    choose_button(ui, value, choice, Button::new(text))
}

/// The same with a picture before the words.
pub fn choose_picture<T: PartialEq>(ui: &mut Ui, value: &mut T, choice: T, picture: &TextureHandle, text: &str) -> Response {
    let picture = egui::Image::new((picture.id(), Vec2::splat(ui.spacing().interact_size.y * 1.6)));
    choose_button(ui, value, choice, Button::image_and_text(picture, text))
}

fn choose_button<T: PartialEq>(ui: &mut Ui, value: &mut T, choice: T, mut button: Button) -> Response {
    let p = palette(ui.ctx());
    let chosen = *value == choice;
    if chosen {
        button = button.fill(p.accent_bg).stroke(Stroke::new(2.0_f32, p.accent));
    }
    let response = ui.add(button);
    if response.clicked() {
        *value = choice;
    }
    focusable(ui, response)
}

/// A column in the middle, at most `width` wide. (A frame's margins end at 127, too little for a large screen.)
pub(super) fn column<R>(ui: &mut Ui, width: f32, content: impl FnOnce(&mut Ui) -> R) -> R {
    let mut rect = ui.available_rect_before_wrap();
    rect = rect.shrink2(Vec2::new(((rect.width() - width) / 2.0).max(0.0).round(), 0.0));
    ui.scope_builder(egui::UiBuilder::new().max_rect(rect), content).inner
}

/// A box for what belongs together, as wide as the page.
pub fn card<R>(ui: &mut Ui, content: impl FnOnce(&mut Ui) -> R) -> R {
    let p = palette(ui.ctx());
    let frame = Frame::new().fill(p.surface).stroke(Stroke::new(1.0_f32, p.line)).corner_radius(CornerRadius::same(CARD_RADIUS)).inner_margin(Margin::same(18));
    let frame = frame.shadow(egui::Shadow { offset: [0, 3], blur: 10, spread: 0, color: p.shadow });
    frame.show(ui, |ui| {
        ui.set_width(ui.available_width());
        content(ui)
    }).inner
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum PadButton {
    Up,
    Down,
    Right,
}

/// The four buttons of a pad with one filled: letters and signs differ between pads, the place does not.
pub fn pad_button(ui: &mut Ui, which: PadButton) {
    let size = ui.text_style_height(&egui::TextStyle::Body);
    let (rect, _) = ui.allocate_exact_size(Vec2::splat(size), Sense::hover());
    let p = palette(ui.ctx());
    let (center, far, dot) = (rect.center(), size * 0.34, size * 0.15);
    for (x, y, filled) in [(0.0, -1.0, which == PadButton::Up), (-1.0, 0.0, false), (1.0, 0.0, which == PadButton::Right), (0.0, 1.0, which == PadButton::Down)] {
        let at = pos2(center.x + x * far, center.y + y * far);
        let fill = if filled { p.accent } else { Color32::TRANSPARENT };
        ui.painter().circle(at, dot, fill, Stroke::new(1.2_f32, if filled { p.accent } else { p.muted }));
    }
}

/// `L1`, `R1`: drawn as a key.
pub fn pad_key(ui: &mut Ui, text: &str) {
    let p = palette(ui.ctx());
    let frame = Frame::new().stroke(Stroke::new(1.0_f32, p.muted)).corner_radius(CornerRadius::same(5)).inner_margin(Margin::symmetric(6, 1));
    frame.show(ui, |ui| ui.label(RichText::new(text).small().color(p.muted)));
}

/// A setting with a few choices: its name, then the choices, wrapped. The chosen one if it changed.
pub fn options<T: PartialEq + Clone>(ui: &mut Ui, name: &str, now: &T, all: &[(T, &str)]) -> Option<T> {
    ui.label(name);
    let mut value = now.clone();
    ui.horizontal_wrapped(|ui| {
        for (choice, text) in all {
            choose(ui, &mut value, choice.clone(), text);
        }
    });
    (value != *now).then_some(value)
}

/// A value the player types elsewhere: the button shows it. `empty`: what stands there without one.
pub fn value(ui: &mut Ui, name: &str, text: &str, empty: &str) -> Response {
    ui.label(name);
    let shown = if text.is_empty() { empty } else { text };
    let response = ui.add(Button::new(shown).wrap());
    focusable(ui, response)
}

/// The text of an error, in the colour of one.
pub fn problem(ui: &mut Ui, text: &str) {
    ui.label(RichText::new(text).color(palette(ui.ctx()).bad));
}

/// A card with its name.
pub fn section<R>(ui: &mut Ui, title: &str, content: impl FnOnce(&mut Ui) -> R) -> R {
    card(ui, |ui| {
        let size = ui.text_style_height(&egui::TextStyle::Body) * 1.15;
        ui.label(RichText::new(title).font(look::title(size)));
        content(ui)
    })
}
