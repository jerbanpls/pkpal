// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (GPL-3.0-or-later): which keys a reset keeps and how its copies are listed.
//! Three ways back to a game that works. None touches a save.

use crate::ini::Ini;
use crate::players::list;
use crate::{fsutil, paths, platform, Error, Explain, Result};
use std::fs;
use std::path::{Path, PathBuf};

pub const BACKUP_DIR: &str = "reset-backup";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Repair {
    GameSettings,
    Controls,
    /// What the game makes again by itself; never the translated shaders.
    Caches,
}

const CACHES: [&str; 3] = ["pipeline_cache.bin", "pipeline_keys.bin", "shader_order.txt"];

/// What survives a reset of the game's settings: where the launcher put things, and who the player is.
fn keep(section: &str, key: &str) -> bool {
    matches!(section, "fs" | "account") || matches!((section, key), ("net", "uid") | ("nvn", "shader_cache" | "dump_missing") | ("play", "player_controls" | "player_ini"))
}

/// One file the repair changes: where it is, how the copy's list names it, and its new text (None: it goes).
struct Step {
    file: PathBuf,
    root: &'static str,
    name: &'static str,
    text: Option<String>,
}

/// Refused while the game runs. Returns the folder with a copy of what was there (`reset-backup/`); None: there was nothing to do.
pub fn run(game_dir: &Path, what: Repair) -> Result<Option<PathBuf>> {
    if platform::game_running() {
        return Err(Error::new("care.game_running"));
    }
    // the caches are the same for all players
    let player = match what {
        Repair::Caches => None,
        _ => Some(list::load(game_dir)?.active),
    };
    repair(game_dir, what, player.as_deref())
}

fn repair(game_dir: &Path, what: Repair, player: Option<&str>) -> Result<Option<PathBuf>> {
    // a profile's id is the name of one folder
    let player = player.filter(|id| !id.is_empty() && id.bytes().all(|b| b.is_ascii_alphanumeric()));
    let own = player.map(|id| game_dir.join("profiles").join(id));
    let mut steps = Vec::new();
    let mut add = |folder: &Path, root: &'static str, name: &'static str| -> Result<()> {
        let file = folder.join(name);
        if !file.is_file() {
            return Ok(());
        }
        let text = match what {
            Repair::GameSettings => {
                let old = Ini::read(&file)?;
                let new = old.filtered(|section, key| key.is_some_and(|key| keep(section, key)));
                if new.all() == old.all() {
                    return Ok(());
                }
                Some(new.to_text())
            }
            Repair::Controls | Repair::Caches => None,
        };
        steps.push(Step { file, root, name, text });
        Ok(())
    };
    match what {
        Repair::GameSettings => {
            add(game_dir, "game", paths::PKP_INI)?;
            own.iter().try_for_each(|own| add(own, "profile", "player.ini"))?;
        }
        Repair::Controls => {
            add(game_dir, "game", paths::CONTROLS_INI)?;
            own.iter().try_for_each(|own| add(own, "profile", paths::CONTROLS_INI))?;
        }
        Repair::Caches => CACHES.iter().try_for_each(|name| add(game_dir, "game", name))?,
    }
    if steps.is_empty() {
        return Ok(None);
    }
    let backup = copy_aside(game_dir, &steps, player).or_error("care.repair.failed")?;
    for (done, step) in steps.iter().enumerate() {
        let changed = match &step.text {
            Some(text) => fsutil::write_atomic(&step.file, text.as_bytes()),
            None => fs::remove_file(&step.file),
        };
        if let Err(e) = changed {
            for step in &steps[..done] {
                let _ = fs::copy(backup.join(step.root).join(step.name), &step.file);
            }
            return Err(Error::new("care.repair.failed").detail(format!("{}: {e}", step.file.display())));
        }
    }
    Ok(Some(backup))
}

/// Copies every file of `steps` into a new folder of `reset-backup/`, with the list the earlier test builds write. A copy that fails
/// takes the folder with it, and nothing was changed yet.
fn copy_aside(game_dir: &Path, steps: &[Step], player: Option<&str>) -> std::io::Result<PathBuf> {
    let parent = game_dir.join(BACKUP_DIR);
    fs::create_dir_all(&parent)?;
    let stamp = fsutil::file_stamp();
    let mut folder = parent.join(&stamp);
    let mut n = 1;
    while let Err(e) = fs::create_dir(&folder) {
        if e.kind() != std::io::ErrorKind::AlreadyExists {
            return Err(e);
        }
        n += 1;
        folder = parent.join(format!("{stamp}-{n}"));
    }
    let copied = (|| {
        for step in steps {
            fs::create_dir_all(folder.join(step.root))?;
            fs::copy(&step.file, folder.join(step.root).join(step.name))?;
        }
        let entries: Vec<_> = steps.iter().map(|s| serde_json::json!({ "root": s.root, "rel": s.name })).collect();
        let mut list = serde_json::json!({ "entries": entries });
        if steps.iter().any(|s| s.root == "profile") {
            list["player"] = player.unwrap_or_default().into();
        }
        fsutil::write_atomic(&folder.join("manifest.json"), list.to_string().as_bytes())
    })();
    copied.inspect_err(|_| {
        let _ = fs::remove_dir_all(&folder); // only what this call made
    })?;
    Ok(folder)
}

#[cfg(test)]
mod tests {
    use super::*;

    const PKP: &str = "[fs]\nsave_dir = save\n; where\n[net]\nserver = x\nuid = aaaa\n[video]\nvsync = 0\n[account]\nnickname = A\n";

    fn install(name: &str) -> fsutil::TestDir {
        let dir = fsutil::TestDir::new(name);
        for (file, text) in [("pkp.ini", PKP), ("controls.ini", "c"), ("pipeline_cache.bin", "p"), ("save/a", "s"), ("shader_cache/spirv/x", "x"),
            ("profiles/p1/player.ini", "[pkp]\ncamera = 0\n"), ("profiles/p1/controls.ini", "own")] {
            fsutil::write_atomic(&dir.join(file), text.as_bytes()).unwrap();
        }
        dir
    }

    fn text(path: PathBuf) -> String {
        fs::read_to_string(path).unwrap()
    }

    #[test]
    fn a_reset_keeps_places_and_identity_and_a_copy_of_what_was_there() {
        let dir = install("repair");
        let backup = repair(&dir, Repair::GameSettings, Some("p1")).unwrap().unwrap();
        let ini = Ini::read(&dir.join("pkp.ini")).unwrap();
        let keys: Vec<String> = ini.all().into_iter().map(|(k, _)| k).collect();
        assert_eq!(keys, ["fs.save_dir", "net.uid", "account.nickname"]);
        assert_eq!(text(backup.join("game/pkp.ini")), PKP);
        assert_eq!(text(backup.join("profile/player.ini")), "[pkp]\ncamera = 0\n");
        assert!(text(backup.join("manifest.json")).contains("\"player\":\"p1\""));
        assert_eq!(repair(&dir, Repair::GameSettings, Some("p1")).unwrap(), None);

        let controls = repair(&dir, Repair::Controls, Some("p1")).unwrap().unwrap();
        assert!(!dir.join("controls.ini").exists() && !dir.join("profiles/p1/controls.ini").exists());
        assert_eq!(text(controls.join("profile/controls.ini")), "own");
        let caches = repair(&dir, Repair::Caches, None).unwrap().unwrap();
        assert_eq!(text(caches.join("game/pipeline_cache.bin")), "p");
        assert!(!dir.join("pipeline_cache.bin").exists() && caches != controls && controls != backup);
        assert_eq!((text(dir.join("save/a")), text(dir.join("shader_cache/spirv/x"))), ("s".into(), "x".into()));
    }

    #[test]
    fn without_a_copy_nothing_is_changed() {
        let dir = install("repair-nocopy");
        fs::write(dir.join(BACKUP_DIR), "a file is in the way").unwrap();
        assert_eq!(repair(&dir, Repair::GameSettings, Some("p1")).unwrap_err().key, "care.repair.failed");
        assert_eq!(text(dir.join("pkp.ini")), PKP);
    }
}
