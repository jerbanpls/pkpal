// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (GPL-3.0-or-later); reading and writing files added by PKPal.
//! A careful line editor for the runtime's ini files (pkp.ini, controls.ini).
//!
//! It never rebuilds the file from a parsed model. Lines are kept as they are; `set` changes only the
//! value text of one `key = value` line (keeping the key spelling, the spacing and any trailing comment)
//! or inserts a new line. Comments, blank lines, unknown keys and the line-ending style survive.
//! Section and key names are case-insensitive, as in the runtime (runtime/docs/CONFIG.md).

use crate::{fsutil, Error, Explain, Result};
use std::path::Path;

#[derive(Clone)]
pub struct Ini {
    lines: Vec<String>,
    eol: &'static str,
    final_eol: bool,
}

fn section_name(line: &str) -> Option<String> {
    let t = line.trim();
    if t.starts_with('[') {
        if let Some(end) = t.find(']') {
            return Some(t[1..end].trim().to_ascii_lowercase());
        }
    }
    None
}

/// Index of the `=` of a key line, or None for blanks, comments, sections and lines without `=`.
fn key_eq(line: &str) -> Option<usize> {
    let t = line.trim_start();
    if t.is_empty() || t.starts_with(';') || t.starts_with('#') || t.starts_with('[') {
        return None;
    }
    line.find('=')
}

/// Splits the text after `=` (leading blanks already removed) into (value, tail), where the tail is
/// the blanks and comment that follow the value.
fn split_value(rest: &str) -> (&str, &str) {
    if let Some(quoted) = rest.strip_prefix('"') {
        if let Some(close) = quoted.find('"') {
            let end = close + 2;
            return (&rest[..end], &rest[end..]);
        }
    }
    let b = rest.as_bytes();
    for i in 1..b.len() {
        if (b[i] == b';' || b[i] == b'#') && (b[i - 1] == b' ' || b[i - 1] == b'\t') {
            let mut s = i;
            while s > 0 && (b[s - 1] == b' ' || b[s - 1] == b'\t') {
                s -= 1;
            }
            return (&rest[..s], &rest[s..]);
        }
    }
    let trimmed = rest.trim_end();
    (trimmed, &rest[trimmed.len()..])
}

fn unquote(v: &str) -> String {
    let v = v.trim();
    if v.len() >= 2 && v.starts_with('"') && v.ends_with('"') {
        v[1..v.len() - 1].to_string()
    } else {
        v.to_string()
    }
}

/// A value is written quoted when the runtime would otherwise misread it.
fn format_value(v: &str) -> String {
    let v: String = v.chars().filter(|c| *c != '\r' && *c != '\n').collect();
    let needs = v != v.trim()
        || v.contains(" ;")
        || v.contains(" #")
        || v.contains("\t;")
        || v.contains("\t#")
        || v.starts_with('"');
    if needs && !v.contains('"') {
        format!("\"{}\"", v)
    } else {
        v
    }
}

impl Ini {
    /// The file, or an empty one when there is none. A file that is not UTF-8 is an error: saving it would damage it.
    pub fn read(path: &Path) -> Result<Ini> {
        let fail = |detail: String| Error::new("error.read_settings").with("file", path.display()).detail(detail);
        match std::fs::read(path) {
            Ok(bytes) => String::from_utf8(bytes).map(|text| Ini::parse(&text)).map_err(|e| fail(e.to_string())),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Ini::empty()),
            Err(e) => Err(fail(e.to_string())),
        }
    }

    pub fn write(&self, path: &Path) -> Result<()> {
        fsutil::write_atomic(path, self.to_text().as_bytes()).or_error("error.save_settings").map_err(|e| e.with("file", path.display()))
    }

    pub fn parse(text: &str) -> Ini {
        let text = text.trim_start_matches('\u{feff}'); // some editors begin a file with it; before a section it would hide its name
        let eol = if text.contains("\r\n") { "\r\n" } else { "\n" };
        let final_eol = text.ends_with('\n');
        let lines = text.lines().map(|l| l.to_string()).collect();
        Ini { lines, eol, final_eol }
    }

    pub fn empty() -> Ini {
        Ini { lines: Vec::new(), eol: "\r\n", final_eol: true }
    }

    /// Line index of the last `key` in `section`, if any.
    fn find(&self, section: &str, key: &str) -> Option<usize> {
        let (section, key) = (section.to_ascii_lowercase(), key.to_ascii_lowercase());
        let mut cur = String::new();
        let mut hit = None;
        for (i, line) in self.lines.iter().enumerate() {
            if let Some(s) = section_name(line) {
                cur = s;
                continue;
            }
            if cur == section {
                if let Some(eq) = key_eq(line) {
                    if line[..eq].trim().to_ascii_lowercase() == key {
                        hit = Some(i);
                    }
                }
            }
        }
        hit
    }

    pub fn get(&self, section: &str, key: &str) -> Option<String> {
        let i = self.find(section, key)?;
        let line = &self.lines[i];
        let eq = key_eq(line)?;
        let rest = line[eq + 1..].trim_start();
        Some(unquote(split_value(rest).0))
    }

    /// Every `section.key` (lower case) with its value; a repeated key keeps the last value.
    pub fn all(&self) -> Vec<(String, String)> {
        let mut cur = String::new();
        let mut out: Vec<(String, String)> = Vec::new();
        for line in &self.lines {
            if let Some(s) = section_name(line) {
                cur = s;
                continue;
            }
            if let Some(eq) = key_eq(line) {
                if cur.is_empty() {
                    continue;
                }
                let k = format!("{}.{}", cur, line[..eq].trim().to_ascii_lowercase());
                let v = unquote(split_value(line[eq + 1..].trim_start()).0);
                if let Some(e) = out.iter_mut().find(|e| e.0 == k) {
                    e.1 = v;
                } else {
                    out.push((k, v));
                }
            }
        }
        out
    }

    pub fn set(&mut self, section: &str, key: &str, value: &str) {
        let value = format_value(value);
        if let Some(i) = self.find(section, key) {
            let line = &self.lines[i];
            let eq = key_eq(line).unwrap();
            let after = &line[eq + 1..];
            let blanks = after.len() - after.trim_start().len();
            let (_, tail) = split_value(&after[blanks..]);
            let new_line = format!("{}{}{}{}", &line[..=eq], &after[..blanks], value, tail);
            self.lines[i] = new_line;
            return;
        }
        let new_line = format!("{} = {}", key, value);
        // insert after the last non-blank line of the section, or start the section at the end
        let target = section.to_ascii_lowercase();
        let mut cur = String::new();
        let mut last_in_section: Option<usize> = None;
        let mut found_section = false;
        for (i, line) in self.lines.iter().enumerate() {
            if let Some(s) = section_name(line) {
                cur = s;
                if cur == target {
                    found_section = true;
                    last_in_section = Some(i);
                }
                continue;
            }
            if cur == target && !line.trim().is_empty() {
                last_in_section = Some(i);
            }
        }
        if found_section {
            self.lines.insert(last_in_section.unwrap() + 1, new_line);
        } else {
            if self.lines.last().is_some_and(|l| !l.trim().is_empty()) {
                self.lines.push(String::new());
            }
            self.lines.push(format!("[{}]", section));
            self.lines.push(new_line);
        }
    }

    /// The lines `keep` takes, as a file of their own (same line endings). `keep(section, Some(key))` decides each `key = value` line;
    /// `keep(section, None)` the section's other lines (header, comments, blanks, lines that are no key such as a binding of the `[`
    /// key), which also go with it when it keeps any key. Lines before the first section are section "".
    pub fn filtered(&self, keep: impl Fn(&str, Option<&str>) -> bool) -> Ini {
        let mut lines = Vec::new();
        let mut block: Vec<String> = Vec::new(); // the current section's lines, header first
        let mut cur = String::new();
        let (mut whole, mut any) = (keep("", None), false);
        let flush = |block: &mut Vec<String>, whole: bool, any: bool, lines: &mut Vec<String>| {
            if whole || any {
                lines.append(block);
            }
            block.clear();
        };
        for line in &self.lines {
            if let Some(s) = section_name(line) {
                flush(&mut block, whole, any, &mut lines);
                cur = s;
                whole = keep(&cur, None);
                any = false;
                block.push(line.clone());
                continue;
            }
            match key_eq(line) {
                Some(eq) => {
                    if keep(&cur, Some(&line[..eq].trim().to_ascii_lowercase())) {
                        block.push(line.clone());
                        any = true;
                    }
                }
                None => block.push(line.clone()),
            }
        }
        flush(&mut block, whole, any, &mut lines);
        Ini { lines, eol: self.eol, final_eol: self.final_eol || self.lines.is_empty() }
    }

    /// This file with `other`'s lines after its own, a blank line between.
    pub fn joined(mut self, other: &Ini) -> Ini {
        if !other.lines.is_empty() {
            if self.lines.last().is_some_and(|l| !l.trim().is_empty()) {
                self.lines.push(String::new());
            }
            self.lines.extend(other.lines.iter().cloned());
        }
        self
    }

    /// Removes every `key` line of `section` (a repeated key too). Returns whether one was there.
    pub fn remove(&mut self, section: &str, key: &str) -> bool {
        let mut removed = false;
        while let Some(i) = self.find(section, key) {
            self.lines.remove(i);
            removed = true;
        }
        removed
    }

    pub fn to_text(&self) -> String {
        let mut s = self.lines.join(self.eol);
        if self.final_eol {
            s.push_str(self.eol);
        }
        s
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_edit_changes_one_value_and_nothing_else() {
        let text = "; mine\r\n[fs]\r\nsave_dir  =  save   ; keep\r\nodd line\r\n\r\n[net]\r\nmode=lan\r\n";
        let mut ini = Ini::parse(text);
        assert_eq!(ini.to_text(), text);
        ini.set("FS", "Save_Dir", "D:/my saves");
        ini.set("fs", "romfs", "x");
        assert_eq!(ini.get("fs", "save_dir").as_deref(), Some("D:/my saves"));
        let expected = "; mine\r\n[fs]\r\nsave_dir  =  D:/my saves   ; keep\r\nodd line\r\nromfs = x\r\n\r\n[net]\r\nmode=lan\r\n";
        assert_eq!(ini.to_text(), expected);
    }

    #[test]
    fn a_value_that_would_read_as_a_comment_is_quoted() {
        let mut ini = Ini::parse("\u{feff}[a]\n");
        ini.set("a", "name", "x ;y");
        assert_eq!(ini.to_text(), "[a]\nname = \"x ;y\"\n");
        assert_eq!(ini.get("a", "name").as_deref(), Some("x ;y"));
        assert!(ini.remove("a", "name") && ini.get("a", "name").is_none());
    }

    #[test]
    fn a_missing_file_is_empty_and_a_damaged_one_an_error() {
        let dir = fsutil::TestDir::new("ini");
        assert!(Ini::read(&dir.join("none.ini")).unwrap().all().is_empty());
        std::fs::write(dir.join("bad.ini"), b"[a]\nb = \xff\n").unwrap();
        assert!(Ini::read(&dir.join("bad.ini")).is_err());
    }
}
