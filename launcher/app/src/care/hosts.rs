// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Which words of a log are the name of a host. The logs are full of other names with dots: files, the areas of the game's log
//! (`nvn.pool`), Python's modules. In doubt it is a host.

/// The project's own page and its updates: nobody's PC.
const PUBLIC: [&str; 2] = ["github.com", "api.github.com"];
/// Endings of files the logs name; none is the end of a host's name anybody has at home.
const FILES: [&str; 47] = [
    "bak", "bat", "bin", "cfg", "conf", "cpp", "crt", "css", "dat", "der", "desktop", "dll", "dylib", "exe", "fdata", "file", "gz", "hpp", "html",
    "ini", "inl", "java", "jpg", "js", "json", "kt", "log", "nso", "nsp", "nup", "nx", "ogg", "old", "part", "png", "pyc", "spv", "tar", "tmp", "toml",
    "ttf", "txt", "wav", "xci", "xml", "yml", "zst",
];
/// Endings that files share with countries and other hosts: a file only without a second dot.
const BOTH: [&str; 9] = ["app", "cc", "md", "new", "pl", "py", "rs", "sh", "zip"];
/// Of those the ones a line number may follow, as a port would.
const SOURCES: [&str; 4] = ["cc", "py", "rs", "sh"];
/// Longer endings a host's name has with one dot only; a country's has two letters. Another word there is an area of the game's log.
const ENDINGS: [&str; 45] = [
    "app", "arpa", "biz", "blog", "casa", "cloud", "club", "com", "corp", "dev", "digital", "domain", "edu", "family", "fun", "game", "games", "gov",
    "home", "host", "info", "internal", "intra", "lan", "life", "link", "live", "local", "localdomain", "mil", "name", "net", "network", "online", "org",
    "page", "pro", "server", "shop", "site", "space", "store", "tech", "website", "xyz",
];

/// `run`: letters, digits, dots, hyphens and underscores. `port`: a colon and a digit follow.
pub fn is_host(run: &str, port: bool) -> bool {
    let labels: Vec<&str> = run.trim_matches('.').split('.').collect();
    let last = *labels.last().unwrap_or(&"");
    // BrokenProcessPool; a host is written in one case, or with a capital at the front
    let mixed = last.chars().zip(last.chars().skip(1)).any(|(a, b)| a.is_lowercase() && b.is_uppercase());
    let last = last.to_lowercase();
    let is = |list: &[&str]| list.contains(&last.as_str());
    let word = last.starts_with("xn--") || (last.chars().count() >= 2 && last.chars().all(char::is_alphabetic));
    if labels.len() < 2 || labels.contains(&"") || !word || mixed || PUBLIC.contains(&run.to_ascii_lowercase().as_str()) {
        return false;
    }
    // libz.so too, and libz.so.debug
    if is(&FILES) || labels[1..].contains(&"so") {
        return false;
    }
    if labels.len() > 2 {
        return !labels.contains(&"pack"); // preload.pack.new
    }
    if port {
        return !is(&SOURCES);
    }
    // one letter before the dot: "j.role", an area of the game's log
    let ending = last.starts_with("xn--") || last.chars().count() == 2 || !last.is_ascii() || is(&ENDINGS);
    ending && labels[0].chars().count() > 1 && !is(&BOTH)
}
