// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (GPL-3.0-or-later): the home, word, room code and address rules; the rest added by PKPal.
//! What a bug report must not show, taken out of a text: what this PC knows to be private (names, home folders, the values of the
//! settings), and anything shaped like a name's place, an address, a code or an id.

use super::hosts;
use crate::config::{self, Config};
use crate::paths;
use std::path::Path;

const REMOVED: &str = "[removed]";
/// Ini keys whose value is blanked (part of the lower-case key, also on a commented-out line).
const SECRET_KEYS: [&str; 11] =
    ["password", "token", "secret", "invite", "room_code", "passphrase", "nickname", "server", "relay", "portal", "address"];
/// Values and names every install has: nobody's, and words the logs need.
const GENERIC: [&str; 16] =
    ["deck", "steamuser", "steamdeck", "root", "user", "admin", "player", "nxrt", "auto", "off", "new", "localhost", "fedora", "bazzite", "true", "default"];

/// Facts of this PC that are not in the game folder.
pub struct Facts {
    pub homes: Vec<String>,
    pub users: Vec<String>,
    pub pcs: Vec<String>,
}

#[derive(Default)]
pub struct Private {
    /// Literal text (any case) and what stands in for it.
    swap: Vec<(String, &'static str)>,
    /// Home folders, replaced (either slash, escaped too) by `~`.
    homes: Vec<String>,
    /// Whole words (any case): names of people and PCs.
    words: Vec<(String, &'static str)>,
}

impl Private {
    pub fn of_this_pc(game_dir: &Path) -> Private {
        let env = |name: &str| std::env::var(name).ok().filter(|v| !v.is_empty());
        let mut homes: Vec<String> = ["HOME", "USERPROFILE"].into_iter().filter_map(env).collect();
        homes.extend(dirs::home_dir().map(|h| h.display().to_string()));
        let mut users: Vec<String> = ["USER", "USERNAME", "LOGNAME"].into_iter().filter_map(env).collect();
        users.extend(homes.iter().filter_map(|h| Some(Path::new(h).file_name()?.to_str()?.to_string())));
        let pcs = crate::platform::pc_name().into_iter().collect();
        let cfg = paths::config_file().and_then(|f| config::written(&f)).unwrap_or_default();
        Private::of(game_dir, &cfg, &Facts { homes, users, pcs })
    }

    pub fn of(game_dir: &Path, cfg: &Config, facts: &Facts) -> Private {
        let mut p = Private { homes: facts.homes.clone(), ..Private::default() };
        facts.users.iter().for_each(|u| p.word(u, "[user]"));
        facts.pcs.iter().for_each(|n| p.word(n, "[pc]"));
        // folders the player chose may carry a name
        let save = paths::save_dir(game_dir);
        for (folder, with) in [(save.as_path(), "<saves>"), (game_dir, "<game>"), (Path::new(cfg.dump_dir.trim()), "<files>")] {
            let text = folder.display().to_string();
            if folder.is_absolute() && folder.parent().is_some() {
                p.swap.push((text.replace('\\', "/"), with));
                p.swap.push((text, with));
            }
        }
        p.settings(&game_dir.join(paths::PKP_INI));
        p.json(&game_dir.join("profiles.json"));
        for profile in std::fs::read_dir(game_dir.join("profiles")).into_iter().flatten().flatten() {
            for file in std::fs::read_dir(profile.path()).into_iter().flatten().flatten() {
                let path = file.path();
                match path.extension().and_then(|e| e.to_str()) {
                    Some("json") => p.json(&path),
                    Some("ini") => p.settings(&path),
                    _ => {}
                }
            }
        }
        // the longest first: a short value may be a part of a long one
        p.swap.sort_by_key(|(n, _)| std::cmp::Reverse(n.len()));
        p.words.sort_by_key(|(n, _)| std::cmp::Reverse(n.len()));
        p
    }

    fn word(&mut self, word: &str, with: &'static str) {
        let word = word.trim();
        let generic = GENERIC.iter().any(|g| g.eq_ignore_ascii_case(word));
        // one Latin letter as a word would take half the log with it
        if !generic && (word.chars().count() >= 2 || !word.is_ascii()) && !word.is_empty() {
            self.words.push((word.to_string(), with));
        }
    }

    fn value(&mut self, value: &str, with: &'static str) {
        let value = value.trim().trim_matches('"');
        if value.len() >= 5 && !GENERIC.iter().any(|g| g.eq_ignore_ascii_case(value)) {
            self.swap.push((value.to_string(), with));
        }
    }

    fn settings(&mut self, file: &Path) {
        let Ok(bytes) = std::fs::read(file) else { return };
        for line in String::from_utf8_lossy(&bytes).lines() {
            let Some((key, value)) = private_line(line) else { continue };
            let value = value.split(" ;").next().unwrap_or("").trim().trim_matches('"');
            if key.contains("nickname") {
                self.word(value, "[player]");
                continue;
            }
            self.value(value, REMOVED);
            // the host alone, as a log may write it with another port
            let host = value.split("://").last().unwrap_or("").split(['/', ':']).next().unwrap_or("");
            if host.contains(['.', '-']) {
                self.value(host, "[host]");
            } else {
                self.word(host, "[host]"); // a PC of the home network has no dot in its name
            }
        }
    }

    /// Every text in a profile file that names or identifies somebody, whatever else the file holds.
    fn json(&mut self, file: &Path) {
        fn walk(p: &mut Private, key: &str, value: &serde_json::Value) {
            match value {
                serde_json::Value::Object(map) => map.iter().for_each(|(k, v)| walk(p, &k.to_ascii_lowercase(), v)),
                serde_json::Value::Array(list) => list.iter().for_each(|v| walk(p, key, v)),
                serde_json::Value::String(text) if key.contains("name") => {
                    p.word(text, "[player]");
                    text.split_whitespace().filter(|w| w.chars().count() >= 3).for_each(|w| p.word(w, "[player]"));
                }
                serde_json::Value::String(text) if key.ends_with("id") || key == "active" => p.value(text, "[id]"),
                _ => {}
            }
        }
        if let Some(value) = std::fs::read(file).ok().and_then(|b| serde_json::from_slice(&b).ok()) {
            walk(self, "", &value);
        }
    }
}

/// `key` and the text after `=` of a settings line that holds something private.
fn private_line(line: &str) -> Option<(String, &str)> {
    let body = line.trim_start().trim_start_matches([';', '#']).trim_start();
    let (key, value) = body.split_once('=')?;
    let key = key.trim().to_ascii_lowercase();
    let secret = SECRET_KEYS.iter().any(|k| key.contains(k)) || key == "host" || key == "uid" || key == "cloud_ca";
    (secret || key.ends_with("_uid") || key.ends_with("account_id")).then_some((key, value))
}

/// An ini with the value of every private key blanked, on commented-out lines too. Comments and layout stay.
pub fn redact_ini(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    for line in text.split_inclusive('\n') {
        match private_line(line) {
            Some((_, value)) => {
                let eol = &line[line.trim_end_matches(['\r', '\n']).len()..];
                out.push_str(line[..line.len() - value.len()].trim_end());
                out.push_str(&format!(" {REMOVED}{eol}"));
            }
            None => out.push_str(line),
        }
    }
    out
}

/// `hay` with every `needle` replaced, ASCII case ignored; `word`: only where no letter or digit touches a Latin needle.
fn replace_ci(hay: &str, needle: &str, with: &str, word: bool) -> String {
    if needle.is_empty() {
        return hay.to_string();
    }
    // ASCII lower-casing keeps every byte where it was, so positions in `low` are positions in `hay`
    let (low, n) = (hay.to_ascii_lowercase(), needle.to_ascii_lowercase());
    let bounded = word && needle.is_ascii(); // Japanese and Chinese write no spaces around a name
    let is_word = |c: Option<char>| c.is_some_and(|c| c.is_ascii_alphanumeric());
    let (mut out, mut at, mut from) = (String::with_capacity(hay.len()), 0, 0);
    while let Some(i) = low[from..].find(&n).map(|i| i + from) {
        let end = i + n.len();
        if bounded && (is_word(hay[..i].chars().next_back()) || is_word(hay[end..].chars().next())) {
            from = i + low[i..].chars().next().map_or(1, |c| c.len_utf8());
            continue;
        }
        out.push_str(&hay[at..i]);
        out.push_str(with);
        (at, from) = (end, end);
    }
    out.push_str(&hay[at..]);
    out
}

/// What follows `marker`, up to the first of `ends` (or the line's end), becomes `with`.
fn after(line: &mut String, marker: &str, ends: &[&str], with: &str) {
    let mut from = 0;
    while let Some(i) = line[from..].find(marker).map(|i| i + from + marker.len()) {
        let len = ends.iter().filter_map(|e| line[i..].rfind(e)).min().unwrap_or_else(|| line[i..].trim_end_matches(['\r', '\n']).len());
        line.replace_range(i..i + len, with);
        from = i + with.len();
    }
}

/// The places where the game and the system write a name that no list of this PC knows: other players, sound devices, folders.
fn by_place(line: &str) -> String {
    let mut s = line.to_string();
    if s.contains("Link Play host ") {
        after(&mut s, " (", &[", "], "[player]");
    }
    // an address the game cannot use may be any text; the first test build logged it
    after(&mut s, "no address the game can use: ", &[], REMOVED);
    after(&mut s, "server id '", &["'"], REMOVED);
    after(&mut s, "server = \"", &["\""], REMOVED);
    if ["SDL3", "CoreAudio", "xaudio2", "[audio]"].iter().any(|a| s.contains(a)) {
        after(&mut s, "device '", &["'"], "[device]");
        after(&mut s, "named '", &["'"], "[device]");
        after(&mut s, ", device ", &[], "[device]");
        after(&mut s, "output device: ", &[], "[device]");
        after(&mut s, "output device (default): ", &[], "[device]");
        after(&mut s, "device = ", &[" matches"], "[device]");
    }
    after(&mut s, "token ", &[" "], REMOVED);
    for marker in ["/home/", "/Users/", "\\Users\\", "\\home\\", "/run/media/", "/media/", "userdata/", "userdata\\"] {
        let mut from = 0;
        while let Some(i) = s[from..].find(marker).map(|i| i + from + marker.len()) {
            let len = s[i..].find(['/', '\\', ' ', '"', '\'', ':']).unwrap_or(s.len() - i);
            let name = &s[i..i + len];
            // "/run/media/<name>" is met twice; a part already replaced stays
            if name.is_empty() || name.starts_with('[') || GENERIC.contains(&name) {
                from = i;
                continue;
            }
            s.replace_range(i..i + len, "[user]");
            from = i;
        }
    }
    s
}

fn is_room_code(run: &str) -> bool {
    let parts: Vec<&str> = run.split('-').collect();
    let shape = parts.len() == 4 && parts.iter().all(|p| p.len() == 4 && p.bytes().all(|b| b.is_ascii_alphanumeric()));
    // four words of four small letters are no code
    shape && (run.bytes().all(|b| !b.is_ascii_lowercase()) || run.bytes().any(|b| b.is_ascii_digit()))
}

fn is_ipv4(s: &str) -> bool {
    let parts: Vec<&str> = s.split('.').collect();
    parts.len() == 4 && parts.iter().all(|p| (1..=3).contains(&p.len()) && p.parse::<u8>().is_ok())
}

fn is_id(s: &str) -> bool {
    let hex = |s: &str| s.bytes().all(|b| b.is_ascii_hexdigit());
    let groups: Vec<&str> = s.split('-').collect();
    (s.len() == 32 && hex(s)) || (groups.iter().map(|g| g.len()).eq([8, 4, 4, 4, 12]) && groups.iter().all(|g| hex(g)))
}

/// A run of name characters: an invite, an id, an address or a room code in it goes.
fn clean_run(run: &str, _: &str, out: &mut String) {
    if run.starts_with("PKCOOP1.") {
        return out.push_str(REMOVED);
    }
    for (i, piece) in run.split('_').enumerate() {
        if i > 0 {
            out.push('_');
        }
        let core = piece.trim_end_matches('.');
        if is_ipv4(core) || is_id(core) {
            out.push_str(if is_id(core) { "[id]" } else { "[ip]" });
            out.push_str(&piece[core.len()..]);
            continue;
        }
        for (j, part) in piece.split('.').enumerate() {
            if j > 0 {
                out.push('.');
            }
            out.push_str(if is_room_code(part) { REMOVED } else if is_id(part) { "[id]" } else { part });
        }
    }
}

/// IPv6 and hardware addresses.
fn clean_address(run: &str, _: &str, out: &mut String) {
    let core = run.trim_end_matches(['.', ':']);
    let bare = core.split('%').next().unwrap_or(core);
    let colons = bare.matches(':').count();
    let mac = colons == 5 && bare.split(':').all(|g| g.len() == 2 && g.bytes().all(|b| b.is_ascii_hexdigit()));
    // "add::bee" would be one too, and is code
    let v6 = colons >= 2 && bare.parse::<std::net::Ipv6Addr>().is_ok() && bare.split(':').filter(|g| !g.is_empty()).count() >= 2
        && (colons >= 3 || bare.bytes().any(|b| b.is_ascii_digit()));
    out.push_str(if mac || v6 { "[ip]" } else { core });
    out.push_str(&run[core.len()..]);
}

/// `name.domain`, with the port after it or without one.
fn clean_host(run: &str, rest: &str, out: &mut String) {
    let core = run.trim_end_matches('.');
    let port = core.len() == run.len() && rest.strip_prefix(':').is_some_and(|r| r.starts_with(|c: char| c.is_ascii_digit()));
    out.push_str(if hosts::is_host(core, port) { "[host]" } else { core });
    out.push_str(&run[core.len()..]);
}

/// Each run of `text` whose characters pass `keep` given to `f`, with what follows it; the characters between runs are kept.
fn by_runs(text: &str, keep: impl Fn(char) -> bool, f: impl Fn(&str, &str, &mut String)) -> String {
    let mut out = String::with_capacity(text.len());
    let mut start = None;
    for (i, c) in text.char_indices() {
        if keep(c) {
            start.get_or_insert(i);
        } else {
            if let Some(s) = start.take() {
                f(&text[s..i], &text[i..], &mut out);
            }
            out.push(c);
        }
    }
    if let Some(s) = start {
        f(&text[s..], "", &mut out);
    }
    out
}

/// A run that is an e-mail address, or the host of a web address other than the project's own page.
fn clean_web(run: &str, _: &str, out: &mut String) {
    if run.contains('@') && run.rsplit('@').next().is_some_and(|d| d.contains('.')) {
        return out.push_str("[email]");
    }
    match run.split_once("://") {
        Some((scheme, rest)) => {
            let host = rest.split(['/', '?']).next().unwrap_or("");
            if host == "github.com" {
                out.push_str(run);
            } else {
                out.push_str(&format!("{scheme}://[host]"));
            }
        }
        None => out.push_str(run),
    }
}

/// `text` without what `private` names, and without anything shaped like a name's place, an address, a code or an id.
pub fn redact(text: &str, private: &Private) -> String {
    let mut s = text.to_string();
    let mut homes: Vec<String> = Vec::new();
    for home in private.homes.iter().map(|h| h.trim_end_matches(['/', '\\'])).filter(|h| h.len() > 1) {
        let back = home.replace('/', "\\");
        homes.extend([home.to_string(), home.replace('\\', "/"), back.replace('\\', "\\\\"), back]);
    }
    homes.sort_by_key(|h| std::cmp::Reverse(h.len()));
    for (needle, with) in &private.swap {
        s = replace_ci(&s, needle, with, false);
    }
    for home in &homes {
        s = replace_ci(&s, home, "~", false);
    }
    s = s.split_inclusive('\n').map(by_place).collect();
    for (word, with) in &private.words {
        s = replace_ci(&s, word, with, true);
    }
    let s = by_runs(&s, |c| !c.is_whitespace() && !"\"'()<>,;".contains(c), clean_web);
    let s = by_runs(&s, |c| c.is_ascii_alphanumeric() || matches!(c, ':' | '.' | '%' | '-'), clean_address);
    let s = by_runs(&s, |c| c.is_alphanumeric() || matches!(c, '.' | '-' | '_'), clean_host);
    by_runs(&s, |c| c.is_ascii_alphanumeric() || matches!(c, '-' | '.' | '_'), clean_run)
}
