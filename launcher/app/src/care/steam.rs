// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (GPL-3.0-or-later): the app id rule and the fields of an entry.
//! PKPal in the player's Steam library: one entry for the launcher and, with two or more players, one for each.
//!
//! Steam keeps `userdata/<account>/config/shortcuts.vdf` in memory and writes it when it closes, so it is only changed while Steam is
//! not running. Every account's file is read and checked before the first one is written; a file this code would not write back byte
//! for byte is left alone. An entry is ours when it starts this program and is named as we name it; no other entry is changed.

use super::icon::png;
use super::steam_vdf::{get_int, get_str, parse, set_str, shortcuts_mut, write, Val};
use crate::config::Icon;
use crate::players::list;
use crate::{fsutil, paths, platform, Error, Explain, Result};
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Status {
    /// Steam is not on this PC; the button is not shown.
    NoSteam,
    /// Steam writes its file when it closes and would lose our entry: ask the player to close it.
    Running,
    Absent,
    Present,
}

const NAME: &str = "PKPal";
const BACKUP: &str = "shortcuts.vdf.pkpal-backup";

type Entry = Vec<(String, Val)>;

pub fn status(game_dir: &Path) -> Result<Status> {
    let _ = game_dir; // one launcher, whichever game folder it uses
    let accounts = accounts(&this_pc_roots());
    Ok(status_of(&accounts, &quoted(&paths::program()), running()))
}

/// Adds the entries, or brings them up to date with the players. A copy of Steam's file is kept.
pub fn add(game_dir: &Path, icon: Icon) -> Result<()> {
    let players = list::load(game_dir)?;
    let players: Vec<(String, String)> = players.profiles.into_iter().map(|p| (p.id, p.name)).collect();
    add_to(&accounts(&this_pc_roots()), &paths::program(), &players, icon, &running)
}

/// Removes our entries and no others.
pub fn remove() -> Result<()> {
    remove_from(&accounts(&this_pc_roots()), &paths::program(), &running)
}

/// Our entries get this picture. Steam's own file stays as it is, so Steam may run; it shows the picture after its next start.
pub(super) fn change_icon(icon: Icon) -> Result<()> {
    change_icon_in(&accounts(&this_pc_roots()), &paths::program(), icon)
}

fn this_pc_roots() -> Vec<PathBuf> {
    dirs::home_dir().map(|home| platform::steam_roots(&home)).unwrap_or_default()
}

fn running() -> bool {
    platform::STEAM_PROCESSES.iter().any(|name| platform::this_pc::program_running(name))
}

/// The account folders (the numbered ones, not the shared 0), each once even when two roots are one install.
fn accounts(roots: &[PathBuf]) -> Vec<PathBuf> {
    let mut found: Vec<(PathBuf, PathBuf)> = Vec::new();
    for root in roots {
        for entry in fs::read_dir(root.join("userdata")).into_iter().flatten().flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            if name != "0" && !name.is_empty() && name.bytes().all(|b| b.is_ascii_digit()) && entry.path().is_dir() {
                let real = fs::canonicalize(entry.path()).unwrap_or_else(|_| entry.path());
                if !found.iter().any(|(r, _)| *r == real) {
                    found.push((real, entry.path()));
                }
            }
        }
    }
    let mut found: Vec<PathBuf> = found.into_iter().map(|(_, path)| path).collect();
    found.sort();
    found
}

/// As Steam writes a program's path.
fn quoted(path: &Path) -> String {
    format!("\"{}\"", path.display())
}

/// The profile our entry opens ("" the launcher itself); None: not an entry of ours.
fn ours<'a>(entry: &'a Entry, exe: &str) -> Option<&'a str> {
    let name = get_str(entry, "AppName")?;
    let options = get_str(entry, "LaunchOptions").unwrap_or("");
    if get_str(entry, "Exe") != Some(exe) {
        return None;
    }
    let id = options.strip_prefix("--profile ").filter(|id| !id.is_empty() && id.bytes().all(|b| b.is_ascii_alphanumeric()));
    match id {
        Some(id) if name.starts_with("PKPal (") => Some(id),
        _ => (name == NAME && options.is_empty()).then_some(""),
    }
}

/// The root map of the file and its bytes; an absent file is an empty one.
fn read(file: &Path) -> Result<(Vec<u8>, Entry)> {
    let unreadable = |why: String| Error::new("care.steam.unreadable").with("file", file.display()).detail(why);
    let bytes = match fs::read(file) {
        Ok(bytes) => bytes,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Vec::new(),
        Err(e) => return Err(unreadable(e.to_string())),
    };
    let root = parse(&bytes).map_err(unreadable)?;
    // anything we would drop or change by writing it back means we do not understand the file
    if !bytes.is_empty() && write(&root) != bytes {
        return Err(unreadable("it does not come back byte for byte".into()));
    }
    Ok((bytes, root))
}

fn status_of(accounts: &[PathBuf], exe: &str, running: bool) -> Status {
    if accounts.is_empty() {
        return Status::NoSteam;
    }
    if running {
        return Status::Running;
    }
    let present = accounts.iter().any(|account| {
        read(&account.join("config/shortcuts.vdf")).is_ok_and(|(_, mut root)| {
            shortcuts_mut(&mut root).iter().any(|(_, v)| matches!(v, Val::Map(e) if ours(e, exe) == Some("")))
        })
    });
    if present { Status::Present } else { Status::Absent }
}

/// Steam's short app id of an entry that is not from the store: CRC-32 of the program and the name, top bit set.
fn short_id(exe: &str, name: &str) -> u32 {
    let mut crc = flate2::Crc::new();
    crc.update(exe.as_bytes());
    crc.update(name.as_bytes());
    crc.sum() | 0x8000_0000
}

fn entry_for(id: u32, name: &str, exe: &str, folder: &str, options: &str, icon: &str) -> Entry {
    let s = |k: &str, v: &str| (k.to_string(), Val::Str(v.to_string()));
    let n = |k: &str, v: u32| (k.to_string(), Val::Int(v));
    vec![
        n("appid", id), s("AppName", name), s("Exe", exe), s("StartDir", folder), s("icon", icon), s("ShortcutPath", ""),
        s("LaunchOptions", options), n("IsHidden", 0), n("AllowDesktopConfig", 1), n("AllowOverlay", 1), n("OpenVR", 0), n("Devkit", 0),
        s("DevkitGameID", ""), n("DevkitOverrideAppID", 0), n("LastPlayTime", 0), s("FlatpakAppID", ""),
        ("tags".to_string(), Val::Map(Vec::new())),
    ]
}

/// (profile id or "", name in Steam) of each entry there should be.
fn wanted(players: &[(String, String)]) -> Vec<(String, String)> {
    let mut wanted = vec![(String::new(), NAME.to_string())];
    if players.len() > 1 {
        // a control character would end the text early in Steam's file
        let clean = |name: &str| name.chars().filter(|c| !c.is_control()).collect::<String>();
        wanted.extend(players.iter().map(|(id, name)| (id.clone(), format!("{NAME} ({})", clean(name)))));
    }
    wanted
}

/// Makes our entries of `root` those of `wanted`; an entry that is there keeps its id and what Steam or the player set. Returns the ids
/// of the entries that need our icon file, and those of the entries that went.
fn sync(root: &mut Entry, program: &Path, wanted: &[(String, String)], grid: &Path) -> (Vec<u32>, Vec<u32>) {
    let exe = quoted(program);
    let folder = quoted(program.parent().unwrap_or(Path::new("")));
    let list = shortcuts_mut(root);
    let mut gone = Vec::new();
    list.retain(|(_, v)| match v {
        Val::Map(e) if ours(e, &exe).is_some_and(|id| !wanted.iter().any(|(w, _)| w == id)) => {
            gone.extend(get_int(e, "appid"));
            false
        }
        _ => true,
    });
    let mut icons = Vec::new();
    for (profile, name) in wanted {
        let options = if profile.is_empty() { String::new() } else { format!("--profile {profile}") };
        let at = list.iter().position(|(_, v)| matches!(v, Val::Map(e) if ours(e, &exe) == Some(profile.as_str())));
        let id = short_id(&exe, name);
        match at.map(|at| &mut list[at].1) {
            Some(Val::Map(entry)) => {
                set_str(entry, "AppName", name);
                set_str(entry, "StartDir", &folder);
                let id = get_int(entry, "appid").unwrap_or(id);
                let icon = icon_file(grid, id).display().to_string();
                if get_str(entry, "icon").is_none_or(|old| old.is_empty() || old == icon) {
                    set_str(entry, "icon", &icon);
                    icons.push(id);
                }
            }
            _ => {
                let icon = icon_file(grid, id).display().to_string();
                let number = list.iter().filter_map(|(k, _)| k.parse::<u32>().ok()).max().map_or(0, |m| m + 1);
                list.push((number.to_string(), Val::Map(entry_for(id, name, &exe, &folder, &options, &icon))));
                icons.push(id);
            }
        }
    }
    (icons, gone)
}

/// Writes the changed files. `changes`: (file, what it holds now, what it should hold). The first copy of a file is kept for good.
fn save_all(changes: &[(PathBuf, Vec<u8>, Vec<u8>)], running: &dyn Fn() -> bool) -> Result<()> {
    let fail = |file: &Path| {
        let file = file.display().to_string();
        move |e: std::io::Error| Error::new("care.steam.failed").with("file", file).detail(e)
    };
    for (file, old, new) in changes {
        let backup = file.with_file_name(BACKUP);
        if old != new && !old.is_empty() && !backup.is_file() {
            fsutil::write_atomic(&backup, old).map_err(fail(file))?;
        }
    }
    if running() {
        return Err(Error::new("care.steam.running"));
    }
    for (file, _, new) in changes.iter().filter(|(_, old, new)| old != new) {
        fsutil::write_atomic(file, new).map_err(fail(file))?;
    }
    Ok(())
}

fn icon_file(grid: &Path, id: u32) -> PathBuf {
    grid.join(format!("{id}_icon.png"))
}

/// A picture that is still exactly one of ours; a player's own is not touched.
fn our_picture(file: &Path) -> bool {
    fs::read(file).is_ok_and(|bytes| Icon::ALL.iter().any(|icon| bytes == png(*icon)))
}

fn write_icon(file: &Path, icon: Icon) -> Result<()> {
    fsutil::write_atomic(file, png(icon)).or_error("care.steam.failed").map_err(|e| e.with("file", file.display()))
}

fn change_icon_in(accounts: &[PathBuf], program: &Path, icon: Icon) -> Result<()> {
    let exe = quoted(program);
    for account in accounts {
        let (_, mut root) = read(&account.join("config/shortcuts.vdf"))?;
        for (_, v) in shortcuts_mut(&mut root).iter() {
            let Val::Map(entry) = v else { continue };
            let (Some(_), Some(id)) = (ours(entry, &exe), get_int(entry, "appid")) else { continue };
            let file = icon_file(&account.join("config/grid"), id);
            if our_picture(&file) {
                write_icon(&file, icon)?;
            }
        }
    }
    Ok(())
}

fn remove_icons(icons: &[PathBuf]) {
    for icon in icons.iter().filter(|icon| our_picture(icon)) {
        let _ = fs::remove_file(icon);
    }
}

fn add_to(accounts: &[PathBuf], program: &Path, players: &[(String, String)], icon: Icon, running: &dyn Fn() -> bool) -> Result<()> {
    if accounts.is_empty() {
        return Err(Error::new("care.steam.missing"));
    }
    if running() {
        return Err(Error::new("care.steam.running"));
    }
    let wanted = wanted(players);
    let (mut changes, mut icons, mut old_icons) = (Vec::new(), Vec::new(), Vec::new());
    for account in accounts {
        let file = account.join("config/shortcuts.vdf");
        let grid = account.join("config/grid");
        let (old, mut root) = read(&file)?;
        let (needed, gone) = sync(&mut root, program, &wanted, &grid);
        icons.extend(needed.into_iter().map(|id| icon_file(&grid, id)));
        old_icons.extend(gone.into_iter().map(|id| icon_file(&grid, id)));
        changes.push((file, old, write(&root)));
    }
    save_all(&changes, running)?;
    for file in icons {
        write_icon(&file, icon)?;
    }
    remove_icons(&old_icons);
    Ok(())
}

fn remove_from(accounts: &[PathBuf], program: &Path, running: &dyn Fn() -> bool) -> Result<()> {
    if running() {
        return Err(Error::new("care.steam.running"));
    }
    let exe = quoted(program);
    let (mut changes, mut icons) = (Vec::new(), Vec::new());
    for account in accounts {
        let file = account.join("config/shortcuts.vdf");
        let (old, mut root) = read(&file)?;
        let mut removed = false;
        shortcuts_mut(&mut root).retain(|(_, v)| match v {
            Val::Map(e) if ours(e, &exe).is_some() => {
                icons.extend(get_int(e, "appid").map(|id| icon_file(&account.join("config/grid"), id)));
                removed = true;
                false
            }
            _ => true,
        });
        if removed {
            changes.push((file, old, write(&root)));
        }
    }
    save_all(&changes, running)?;
    remove_icons(&icons);
    Ok(())
}

#[cfg(test)]
#[path = "steam_tests.rs"]
mod tests;
