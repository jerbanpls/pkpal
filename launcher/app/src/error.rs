// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The one kind of error: a text the player understands (a key of i18n/en.json) and a detail for the log. The window shows `text()`,
//! the log gets `log_line()`. The detail (a path, what the system said) is English and never the only thing a player sees.

use crate::i18n;

pub type Result<T> = std::result::Result<T, Error>;

/// The key of an end the player asked for; `jobs` makes Paused or Cancelled of it.
const STOPPED: &str = "error.stopped";

#[derive(Clone, Debug, PartialEq)]
pub struct Error {
    pub key: &'static str,
    pub args: Vec<(&'static str, String)>,
    pub detail: String,
    /// Arguments only the player sees.
    private: Vec<&'static str>,
}

impl Error {
    pub fn new(key: &'static str) -> Error {
        Error { key, args: Vec::new(), detail: String::new(), private: Vec::new() }
    }

    /// Fills `{name}` in the text.
    pub fn with(mut self, name: &'static str, value: impl ToString) -> Error {
        self.args.push((name, value.to_string()));
        self
    }

    /// The same for what the player typed and nobody else should read, an address or a name: the log says only that there was one.
    pub fn with_private(mut self, name: &'static str, value: impl ToString) -> Error {
        self.private.push(name);
        self.with(name, value)
    }

    /// For the log. A second detail goes in front: the outer step first.
    pub fn detail(mut self, detail: impl ToString) -> Error {
        let detail = detail.to_string();
        self.detail = if self.detail.is_empty() { detail } else { format!("{detail}: {}", self.detail) };
        self
    }

    /// Work that ended because the player pressed Pause or Cancel.
    pub fn stopped() -> Error {
        Error::new(STOPPED)
    }

    pub fn is_stopped(&self) -> bool {
        self.key == STOPPED
    }

    /// A part another step fills in. `what`: the function, for the log.
    pub fn not_built(what: &'static str) -> Error {
        Error::new("error.not_built").detail(what)
    }

    /// In the player's language.
    pub fn text(&self) -> String {
        self.fill(i18n::t(self.key), &[])
    }

    /// In English, whatever the player's language is: logs are read by others.
    pub fn log_line(&self) -> String {
        let text = self.fill(i18n::english(self.key), &self.private);
        if self.detail.is_empty() { text } else { format!("{text} [{}]", self.detail) }
    }

    fn fill(&self, text: &str, hidden: &[&str]) -> String {
        let shown = |name, value| if hidden.contains(&name) { &"[removed]" as &dyn std::fmt::Display } else { value };
        i18n::fill(text, &self.args.iter().map(|(name, value)| (*name, shown(*name, value))).collect::<Vec<_>>())
    }
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.text())
    }
}

impl std::error::Error for Error {}

/// `std::fs::write(p, d).or_error("error.save_settings")?`: the player's text for a failure of the system or of carried code (`Result<_, String>`),
/// whose own words become the detail.
pub trait Explain<T> {
    fn or_error(self, key: &'static str) -> Result<T>;
}

impl<T, E: std::fmt::Display> Explain<T> for std::result::Result<T, E> {
    fn or_error(self, key: &'static str) -> Result<T> {
        self.map_err(|e| Error::new(key).detail(e))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_player_sees_the_text_and_the_log_the_detail() {
        let failed: std::result::Result<(), String> = Err("disk on fire".into());
        let e = failed.or_error("error.save_settings").unwrap_err().detail("launcher.json");
        assert!(!e.text().contains("fire"));
        assert!(e.log_line().ends_with("[launcher.json: disk on fire]"));
        let e = Error::new("net.bad_address").with_private("address", "zoe.example");
        assert!(e.text().contains("zoe.example") && e.log_line().contains("[removed]") && !e.log_line().contains("zoe"));
        assert!(Error::stopped().is_stopped() && !e.is_stopped());
    }
}
