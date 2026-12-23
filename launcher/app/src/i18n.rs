// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The texts. Every sentence a player sees has a key in launcher/i18n/en.json; `t("tab.play")` gives it in the chosen language, or in
//! English where the translation is missing. Keys start with the folder or page they belong to. A key beginning with `_` is a note.

use std::collections::HashMap;
use std::fmt::Display;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::OnceLock;

pub struct Language {
    /// As in the file's name and in launcher.json.
    pub code: &'static str,
    /// The language's name in itself, for the list in Settings.
    pub name: &'static str,
    json: &'static str,
}

macro_rules! languages {
    ($($code:literal $name:literal),* $(,)?) => {
        &[$(Language { code: $code, name: $name, json: include_str!(concat!("../../i18n/", $code, ".json")) }),*]
    };
}

/// English first: it is complete, and the others fall back to it.
pub const LANGUAGES: &[Language] = languages![
    "en" "English", "de" "Deutsch", "es" "Español", "fr" "Français", "id" "Bahasa Indonesia", "it" "Italiano",
    "ja" "日本語", "ko" "한국어", "pt-BR" "Português (Brasil)", "zh-CN" "简体中文", "zh-TW" "繁體中文",
];

static CURRENT: AtomicUsize = AtomicUsize::new(0);

fn index() -> usize {
    #[cfg(test)]
    if let Some(i) = IN_THIS_TEST.get() {
        return i;
    }
    CURRENT.load(Ordering::Relaxed)
}

// tests run side by side: one that walks the languages must not change the words under another
#[cfg(test)]
thread_local!(static IN_THIS_TEST: std::cell::Cell<Option<usize>> = const { std::cell::Cell::new(None) });

#[cfg(test)]
pub fn set_in_this_test(code: &str) {
    IN_THIS_TEST.set(closest(code));
}

pub type Texts = HashMap<String, String>;

fn tables() -> &'static [Texts] {
    static TABLES: OnceLock<Vec<Texts>> = OnceLock::new();
    // a file that does not parse is caught by the tests; here it only means English
    TABLES.get_or_init(|| LANGUAGES.iter().map(|l| serde_json::from_str(l.json).unwrap_or_default()).collect())
}

/// The language with this code, or the closest: `de_AT.UTF-8` is German, `zh-Hant-HK` the Chinese of Taiwan, `pt_PT` that of Brazil.
fn closest(code: &str) -> Option<usize> {
    let code = code.split(['.', '@']).next().unwrap_or("").replace('_', "-").to_ascii_lowercase();
    let is = |l: &Language| l.code.eq_ignore_ascii_case(&code);
    if let Some(i) = LANGUAGES.iter().position(is) {
        return Some(i);
    }
    let main = code.split('-').next().filter(|m| !m.is_empty())?;
    let wanted = match main {
        "zh" if ["hant", "tw", "hk", "mo"].iter().any(|r| code.split('-').any(|part| part == *r)) => "zh-TW",
        "zh" => "zh-CN",
        "pt" => "pt-BR",
        "in" => "id", // the code Indonesian had before 1989; some systems still give it
        _ => main,
    };
    LANGUAGES.iter().position(|l| l.code == wanted)
}

/// Chooses the language; empty: that of the system.
pub fn set(code: &str) {
    let system = || crate::platform::system_language().and_then(|l| closest(&l));
    let index = if code.is_empty() { system() } else { closest(code) };
    CURRENT.store(index.unwrap_or(0), Ordering::Relaxed);
}

pub fn current() -> &'static Language {
    &LANGUAGES[index()]
}

/// The chosen language is written without accents or other signs, so that a font of plain Latin letters can do for all of it.
pub fn plain_latin() -> bool {
    static PLAIN: OnceLock<Vec<bool>> = OnceLock::new();
    let plain = |texts: &Texts| texts.iter().all(|(key, text)| key.starts_with('_') || text.is_ascii());
    PLAIN.get_or_init(|| tables().iter().map(plain).collect())[index()]
}

/// The text of `key` in the chosen language.
pub fn t(key: &'static str) -> &'static str {
    tables()[index()].get(key).map(String::as_str).unwrap_or_else(|| english(key))
}

/// The text of `key` in English; the key itself when there is none (a test finds those).
pub fn english(key: &'static str) -> &'static str {
    tables()[0].get(key).map_or(key, String::as_str)
}

/// `t` with its `{name}` places filled: `tf("error.no_folder", &[("folder", &name)])`.
pub fn tf(key: &'static str, args: &[(&str, &dyn Display)]) -> String {
    fill(t(key), args)
}

/// In one pass, so that a value holding `{...}` (a profile's name) stays as it is.
pub fn fill(text: &str, args: &[(&str, &dyn Display)]) -> String {
    let mut out = String::with_capacity(text.len() + 16);
    let mut rest = text;
    while let Some(open) = rest.find('{') {
        out.push_str(&rest[..open]);
        rest = &rest[open..];
        let known = rest.find('}').and_then(|close| Some((close, args.iter().find(|(name, _)| *name == &rest[1..close])?)));
        match known {
            Some((close, (_, value))) => {
                out.push_str(&value.to_string());
                rest = &rest[close + 1..];
            }
            None => {
                out.push('{');
                rest = &rest[1..];
            }
        }
    }
    out + rest
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeSet;

    fn places(text: &str) -> BTreeSet<&str> {
        text.split('{').skip(1).filter_map(|p| p.split_once('}')).map(|(name, _)| name).collect()
    }

    fn is_text(key: &str) -> bool {
        !key.starts_with('_')
    }

    #[test]
    fn every_language_has_only_keys_and_places_of_the_english_one() {
        let english: Texts = serde_json::from_str(LANGUAGES[0].json).unwrap();
        for l in LANGUAGES {
            let texts: Texts = serde_json::from_str(l.json).unwrap_or_else(|e| panic!("{}.json: {e}", l.code));
            // one key a line; a key written twice would silently lose its first text
            assert_eq!(l.json.matches("\": \"").count(), texts.len(), "{}.json: a key twice, or two on one line", l.code);
            for (key, text) in texts.iter().filter(|(key, _)| is_text(key)) {
                let of = english.get(key).unwrap_or_else(|| panic!("{}.json: {key} is not in en.json", l.code));
                assert_eq!(places(text), places(of), "{}.json: {key}", l.code);
                assert!(!text.trim().is_empty(), "{}.json: {key} is empty", l.code);
            }
        }
    }

    /// For a release: `cargo test -- --ignored translations` names what still falls back to English.
    #[test]
    #[ignore = "translations may lag behind while the launcher is being built"]
    fn translations_are_complete() {
        let mut missing = Vec::new();
        for (l, texts) in LANGUAGES.iter().zip(tables()).skip(1) {
            missing.extend(tables()[0].keys().filter(|key| is_text(key) && !texts.contains_key(*key)).map(|key| format!("{} {key}", l.code)));
        }
        missing.sort();
        assert!(missing.is_empty(), "{} missing:\n{}", missing.len(), missing.join("\n"));
    }

    #[test]
    fn the_systems_language_finds_ours() {
        let code = |c| closest(c).map(|i| LANGUAGES[i].code);
        assert_eq!(code("de_AT.UTF-8"), Some("de"));
        assert_eq!(code("zh-Hant-HK"), Some("zh-TW"));
        assert_eq!(code("zh_CN.UTF-8"), Some("zh-CN"));
        assert_eq!(code("pt_PT"), Some("pt-BR"));
        assert_eq!(code("C.UTF-8"), None);
        assert_eq!(code(""), None);
    }

    #[test]
    fn places_are_filled_once_and_unknown_ones_stay() {
        assert_eq!(fill("{a} of {b}, {c}", &[("a", &"{b}"), ("b", &2)]), "{b} of 2, {c}");
        assert_eq!(fill("open { end", &[]), "open { end");
    }
}
