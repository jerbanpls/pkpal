// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The rules of ARCHITECTURE.md that a machine can check, over the sources themselves.

use crate::i18n;
use std::path::{Path, PathBuf};

fn sources(folder: &Path, out: &mut Vec<(PathBuf, String)>) {
    for entry in std::fs::read_dir(folder).unwrap().flatten() {
        let path = entry.path();
        if path.is_dir() {
            sources(&path, out);
        } else if path.extension().is_some_and(|e| e == "rs") && !path.to_string_lossy().ends_with("tests.rs") {
            out.push((path.clone(), std::fs::read_to_string(&path).unwrap()));
        }
    }
}

fn all() -> Vec<(PathBuf, String)> {
    let mut out = Vec::new();
    sources(&Path::new(env!("CARGO_MANIFEST_DIR")).join("src"), &mut out);
    assert!(out.len() > 30);
    out
}

#[test]
fn only_platform_asks_which_system_it_is() {
    for (path, text) in all().iter().filter(|(path, _)| !path.components().any(|c| c.as_os_str() == "platform")) {
        for word in ["cfg(windows", "cfg!(windows", "cfg(unix", "cfg!(unix", "target_os", "not(windows", "std::os::"] {
            assert!(!text.contains(word), "{}: {word}", path.display());
        }
    }
}

/// A tool started past `platform::Tool` opens a console window on Windows and outlives the launcher. The game is no tool.
#[test]
fn tools_start_through_the_platform() {
    for (path, text) in all().iter().filter(|(path, _)| !path.components().any(|c| c.as_os_str() == "platform")) {
        assert!(!text.contains(".output()"), "{}: .output()", path.display());
        assert!(!text.contains(".spawn()") || path.ends_with("play/start.rs"), "{}: .spawn()", path.display());
    }
}

#[test]
fn no_file_is_longer_than_500_lines() {
    for (path, text) in all() {
        assert!(text.lines().count() <= 500, "{}: split it by job", path.display());
    }
}

/// The first text argument of each call that takes a key.
#[test]
fn every_key_in_the_sources_has_an_english_text() {
    let calls = ["t(\"", "tf(\"", "Error::new(\"", ".or_error(\"", "console::run(\"", ".start_job(\"", "Job::start(\"", "text_of(\""];
    for (path, text) in all() {
        for call in calls {
            for (at, _) in text.match_indices(call) {
                if text[..at].ends_with(|c: char| c.is_alphanumeric() || c == '_') && !call.starts_with('.') {
                    continue; // another function whose name ends the same way
                }
                let key: &str = text[at + call.len()..].split('"').next().unwrap();
                let key: &'static str = key.to_string().leak();
                assert_ne!(i18n::english(key), key, "{}: no text for {key}", path.display());
            }
        }
    }
}
