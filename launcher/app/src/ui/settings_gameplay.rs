// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Settings > Gameplay: a switch for every extra of the runtime (players::extras), its settings below it while it is on.

use super::settings::{SettingsPage, Values};
use super::{widgets, Cx};
use crate::i18n::{english, t};
use crate::players::extras::{self, Extra};
use crate::players::settings::{File, Key};
use eframe::egui;

pub(super) const fn key(extra: &Extra) -> Key {
    Key(File::Game, "pkp", extra.key)
}

fn value<'a>(v: &'a Values, extra: &Extra) -> &'a str {
    v.get(&("pkp", extra.key)).map_or(extra.default, String::as_str)
}

/// The game as it came: while it is on, no extra runs, whatever its own switch says.
pub(super) const VANILLA: Key = Key(File::Game, "pkp", "vanilla");

/// As the runtime reads a bool.
fn is_on(word: &str) -> bool {
    ["1", "true", "yes", "on"].iter().any(|yes| word.eq_ignore_ascii_case(yes))
}

impl SettingsPage {
    pub(super) fn gameplay(&mut self, ui: &mut egui::Ui, cx: &mut Cx, v: &Values) {
        let mut vanilla = v.get(&("pkp", "vanilla")).is_some_and(|word| is_on(word));
        if widgets::switch(ui, &mut vanilla, t("settings.vanilla")).changed() {
            self.write(cx, &[(VANILLA, Some(if vanilla { "1" } else { "0" }))]);
        }
        widgets::note(ui, t("settings.vanilla_note"));
        if vanilla {
            return;
        }
        widgets::note(ui, t("settings.gameplay_note"));
        for switch in extras::all().iter().filter(|e| e.parent.is_none()) {
            let mut on = is_on(value(v, switch));
            if widgets::switch(ui, &mut on, t(switch.text)).changed() {
                self.write(cx, &[(key(switch), Some(if on { "1" } else { "0" }))]);
            }
            if !on {
                continue;
            }
            note(ui, switch);
            for extra in extras::all().iter().filter(|e| e.parent == Some(switch.key)) {
                match extra.range {
                    Some((min, max)) => self.number(ui, cx, v, extra, min..=max),
                    None => {
                        let mut on = is_on(value(v, extra));
                        if widgets::switch(ui, &mut on, t(extra.text)).changed() {
                            self.write(cx, &[(key(extra), Some(if on { "1" } else { "0" }))]);
                        }
                    }
                }
                note(ui, extra);
            }
        }
    }

    fn number(&mut self, ui: &mut egui::Ui, cx: &mut Cx, v: &Values, extra: &Extra, range: std::ops::RangeInclusive<i64>) {
        let all: Vec<(String, String)> = range
            .map(|n| (n.to_string(), if n == 0 { t("settings.off").to_string() } else { n.to_string() }))
            .collect();
        let all: Vec<(String, &str)> = all.iter().map(|(value, name)| (value.clone(), name.as_str())).collect();
        if let Some(chosen) = widgets::options(ui, t(extra.text), &value(v, extra).to_string(), &all) {
            self.write(cx, &[(key(extra), Some(&chosen))]);
        }
    }
}

fn note(ui: &mut egui::Ui, extra: &Extra) {
    if english(extra.note) != extra.note {
        widgets::note(ui, t(extra.note));
    }
}
