// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (player_session.rs, GPL-3.0-or-later), reshaped by PKPal.
//! The running game's Players tab: it gets the list of profiles in a folder of its own, and may ask for another one to be the
//! player of the next start. Nothing changes until the game has ended well.

use crate::players::list::{self, Players, Profile};
use crate::{Error, Explain, Result};
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicU32, Ordering};

/// The names the runtime reads (runtime/games/pkp/ui/pkp_player_session.cpp).
const VARIABLE: &str = "RECOMPIA_SESSION_DIR";
const MAGIC: &[u8; 8] = b"RCPPLY01";
const MAX_PLAYERS: usize = 256;
const MAX_ID: usize = 64;

pub(super) struct Session {
    root: PathBuf,
    players: Players,
}

fn snapshot(players: &Players) -> Option<Vec<u8>> {
    let active = players.profiles.iter().position(|p| p.id == players.active).unwrap_or(0);
    if players.profiles.len() > MAX_PLAYERS {
        return None;
    }
    let mut bytes = MAGIC.to_vec();
    bytes.extend_from_slice(&(active as u32).to_le_bytes());
    bytes.extend_from_slice(&(players.profiles.len() as u32).to_le_bytes());
    for p in &players.profiles {
        if p.id.len() > MAX_ID || p.name.len() > 256 || p.name.contains('\0') {
            return None;
        }
        for text in [&p.id, &p.name] {
            bytes.extend_from_slice(&(text.len() as u32).to_le_bytes());
            bytes.extend_from_slice(text.as_bytes());
        }
    }
    Some(bytes)
}

impl Session {
    /// A new folder per start; a request of an earlier game is never seen.
    pub(super) fn start(game_dir: &Path, command: &mut Command) -> Result<Session> {
        command.env_remove(VARIABLE);
        let players = list::load(game_dir)?;
        let bytes = snapshot(&players).ok_or_else(|| Error::new("players.files").detail("player list too large"))?;
        static COUNT: AtomicU32 = AtomicU32::new(0);
        let name = format!("pkpal-session-{}-{}-{}", std::process::id(), crate::timefmt::now(), COUNT.fetch_add(1, Ordering::Relaxed));
        let root = std::env::temp_dir().join(name);
        fs::create_dir(&root).or_error("players.files")?;
        let session = Session { root, players };
        fs::write(session.root.join("players.bin"), bytes).or_error("players.files")?;
        command.env(VARIABLE, &session.root);
        Ok(session)
    }

    /// The id the game asked for, when it was in this start's list and both identities are still what they were.
    fn requested(&self, now: &Players) -> Option<String> {
        let mut bytes = Vec::new();
        fs::File::open(self.root.join("next-player")).ok()?.take(MAX_ID as u64 + 2).read_to_end(&mut bytes).ok()?;
        let id = std::str::from_utf8(bytes.strip_suffix(b"\n")?).ok()?;
        let find = |players: &Players, id: &str| players.profiles.iter().find(|p| p.id == id).cloned();
        let chosen = find(&self.players, id)?;
        let before = self.players.active();
        let same = |p: &Profile| find(now, &p.id).is_some_and(|n| n.uid == p.uid && n.net_uid == p.net_uid);
        (id != before.id && now.active().id == before.id && same(before) && same(&chosen)).then_some(chosen.id)
    }

    /// After the game and its copies of the save have ended. A crash drops the request.
    pub(super) fn finish(&self, game_dir: &Path, ended_well: bool) -> Result<()> {
        if !ended_well {
            return Ok(());
        }
        if let Some(id) = self.requested(&list::load(game_dir)?) {
            list::select(game_dir, &id)?;
        }
        Ok(())
    }
}

impl Drop for Session {
    fn drop(&mut self) {
        // only our own files; never a recursive removal
        for name in ["players.bin", "next-player", "next-player.tmp"] {
            let _ = fs::remove_file(self.root.join(name));
        }
        let _ = fs::remove_dir(&self.root);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_a_listed_player_with_unchanged_identity_is_chosen() {
        let dir = crate::fsutil::TestDir::new("session");
        list::add(&dir, "Misty").unwrap();
        let players = list::load(&dir).unwrap();
        let mut command = Command::new("game");
        let session = Session::start(&dir, &mut command).unwrap();
        let ask = |text: &str| {
            fs::write(session.root.join("next-player"), text).unwrap();
            session.requested(&players)
        };
        assert_eq!(ask("default\n").as_deref(), Some("default"));
        assert_eq!(ask("default"), None);
        assert_eq!(ask("../x\n"), None);
        assert_eq!(ask(&format!("{}\n", players.active)), None);
        ask("default\n");
        session.finish(&dir, false).unwrap();
        assert_eq!(list::load(&dir).unwrap().active, players.active);
        session.finish(&dir, true).unwrap();
        assert_eq!(list::load(&dir).unwrap().active, "default");
        let root = session.root.clone();
        drop(session);
        assert!(!root.exists());
    }
}
