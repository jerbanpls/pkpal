// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The game's extras and their settings, as the runtime publishes them: the rows of its schema's "gameplay" group, but for the hidden
//! ones. There is no list of our own: a row added to the runtime's settings table is one more control of Settings > Gameplay.

use super::scope;
use serde_json::Value;
use std::sync::OnceLock;

#[derive(Debug)]
pub struct Extra {
    /// The [pkp] key of pkp.ini.
    pub key: &'static str,
    /// The switch this is a setting of; none for a switch.
    pub parent: Option<&'static str>,
    /// The runtime's default, as the file would say it.
    pub default: &'static str,
    /// A number's range; none for a switch.
    pub range: Option<(i64, i64)>,
    /// Keys of its name, and of the sentence below it (there may be none) in launcher/i18n.
    pub text: &'static str,
    pub note: &'static str,
}

fn of(row: &'static Value) -> Option<Extra> {
    let word = |name: &str| row.get(name).and_then(Value::as_str);
    let key = word("key")?;
    if word("group") != Some("gameplay") || row.get("hidden").and_then(Value::as_bool) == Some(true) {
        return None;
    }
    let number = |name: &str| row.get(name).and_then(Value::as_i64);
    let range = number("min").zip(number("max"));
    let text: &'static str = format!("settings.extra_{key}").leak();
    Some(Extra { key, parent: word("parent"), default: word("default")?, range, text, note: format!("{text}_note").leak() })
}

/// In the runtime's order.
pub fn all() -> &'static [Extra] {
    static ALL: OnceLock<Vec<Extra>> = OnceLock::new();
    ALL.get_or_init(|| scope::game_rows().iter().filter_map(of).collect())
}
