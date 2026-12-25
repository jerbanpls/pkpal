// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Typing one value. With the mouse a text field (paste works); with the pad keys on the screen, since a handheld may have no other.

use super::{widgets, Cx, Input};
use crate::i18n::t;
use eframe::egui::{self, Button, TextEdit};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Keys {
    Text,
    /// An IPv4 address with an optional port.
    Address,
    Number,
}

/// Characters of the largest text that fit one line of the smallest window.
const ONE_LINE: usize = 22;

/// Closer than other controls, so that all of it fits the smallest window in every language (reach_tests.rs).
const CLOSE: egui::Vec2 = egui::vec2(6.0, 6.0);

pub struct Entry {
    title: String,
    text: String,
    keys: Keys,
    /// Characters at most.
    max: usize,
    capitals: bool,
    field_focused: bool,
}

impl Entry {
    pub fn new(title: impl Into<String>, text: impl Into<String>, keys: Keys, max: usize) -> Entry {
        Entry { title: title.into(), text: text.into(), keys, max, capitals: false, field_focused: false }
    }

    fn rows(&self) -> &'static [&'static str] {
        match self.keys {
            Keys::Address => &["123", "456", "789", ".0:"],
            Keys::Number => &["123", "456", "789", "0"],
            Keys::Text => &["1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm", "-_.!?'&"],
        }
    }

    fn push(&mut self, c: char) {
        if self.text.chars().count() < self.max {
            self.text.push(c);
        }
    }

    /// As much as fits one line, so that the keys stay where they are while the text grows.
    fn end_of_text(&self) -> String {
        match self.text.char_indices().rev().nth(ONE_LINE - 1) {
            Some((from, _)) if from > 0 => format!("...{}", &self.text[from..]),
            _ => self.text.clone(),
        }
    }

    /// None while typing; Some(None) for Cancel.
    pub fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) -> Option<Option<String>> {
        let mut done = false;
        if cx.input == Input::Mouse {
            widgets::heading(ui, &self.title);
            // as far from its round ends as a button's word
            let margin = egui::Margin::from(ui.spacing().button_padding);
            let mut field = ui.add(TextEdit::singleline(&mut self.text).char_limit(self.max).desired_width(f32::INFINITY).margin(margin));
            if !std::mem::replace(&mut self.field_focused, true) {
                field.request_focus();
            }
            done = field.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter));
            field.rect += margin; // egui gives the text's place; the ring goes around the field
            widgets::focusable(ui, field);
        } else {
            widgets::card(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 2.0;
                widgets::note(ui, &self.title);
                ui.heading(format!("{}_", self.end_of_text()));
            });
        }
        let mut cancel = false;
        // beside the keys, so that all of it fits the smallest window
        ui.horizontal_top(|ui| {
            if cx.input == Input::Pad {
                ui.vertical(|ui| self.pad_keys(ui));
                ui.add_space(16.0);
                ui.vertical(|ui| {
                    ui.spacing_mut().item_spacing.y = CLOSE.y;
                    ui.style_mut().wrap_mode = Some(egui::TextWrapMode::Extend);
                    self.editing_keys(ui);
                    done |= widgets::button(ui, t("ui.done")).clicked();
                    cancel = widgets::button(ui, t("ui.cancel")).clicked();
                });
            } else {
                cancel = widgets::button(ui, t("ui.cancel")).clicked();
                done |= widgets::button(ui, t("ui.done")).clicked();
            }
        });
        if done {
            return Some(Some(self.text.trim().to_string()));
        }
        cancel.then_some(None)
    }

    fn pad_keys(&mut self, ui: &mut egui::Ui) {
        let side = ui.spacing().interact_size.y;
        ui.spacing_mut().item_spacing = CLOSE;
        let mut pressed = None;
        for row in self.rows() {
            ui.horizontal(|ui| {
                for c in row.chars() {
                    let c = if self.capitals { c.to_ascii_uppercase() } else { c };
                    let key = ui.add(Button::new(c.to_string()).min_size(egui::vec2(side, side)));
                    if widgets::focusable(ui, key).clicked() {
                        pressed = Some(c);
                    }
                }
            });
        }
        if let Some(c) = pressed {
            self.push(c);
        }
    }

    /// What a keyboard has beside its characters.
    fn editing_keys(&mut self, ui: &mut egui::Ui) {
        if widgets::button(ui, t("ui.delete")).clicked() {
            self.text.pop();
        }
        if self.keys == Keys::Text {
            if widgets::button(ui, t("ui.space")).clicked() {
                self.push(' ');
            }
            widgets::switch(ui, &mut self.capitals, t("ui.capitals"));
        }
    }
}
