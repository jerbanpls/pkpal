// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (saveimport.rs, GPL-3.0-or-later), split off by PKPal.
//! Which folder under `save/account/` is the active player's save, and the `.meta` beside it. The runtime keeps an account save at
//! `<save_dir>/account/<uid bytes as 32 hex>/` with `<same>.meta` next to it.

use super::{list, read_ini, store};
use crate::paths;
use std::path::{Path, PathBuf};

/// Program id of the game (little-endian in the save attribute).
pub(super) const PROGRAM_ID: u64 = 0x0400_A3A0_1EE4_C000;
/// The runtime's built-in local user: [account] uid is hi then lo; the save folder is each u64 little-endian.
pub(super) const BUILT_IN_UID: &str = "000000000000000141434e4852656370";
/// Size and journal size the runtime gives the account save.
const ACCOUNT_SAVE_SIZE: u64 = 0x400_0000;

/// [account] uid (32 hex digits: hi then lo) to the folder name the runtime uses.
pub fn uid_key(uid_hex: &str) -> Option<String> {
    let h = uid_hex.trim();
    if h.len() != 32 || !h.bytes().all(|c| c.is_ascii_hexdigit()) {
        return None;
    }
    let le = |s: &str| -> String { u64::from_str_radix(s, 16).unwrap_or(0).to_le_bytes().iter().map(|b| format!("{b:02x}")).collect() };
    Some(format!("{}{}", le(&h[..16]), le(&h[16..])))
}

/// The folder for [account] uid: that uid's, or the built-in user's when it is empty (or no uid).
pub fn account_key_of(uid_hex: &str) -> String {
    uid_key(uid_hex).or_else(|| uid_key(BUILT_IN_UID)).unwrap_or_default()
}

fn app_hex() -> String {
    PROGRAM_ID.to_le_bytes().iter().map(|b| format!("{b:02x}")).collect()
}

/// The save folder, and the account folder the game plays for the active player: the profile's own, else that of [account] uid.
pub(crate) fn locate(game_dir: &Path) -> (PathBuf, String) {
    let save = paths::save_dir(game_dir);
    if store::exists(game_dir) {
        let key = account_key_of(&list::stored(game_dir).active().uid);
        return (save, key);
    }
    let uid = read_ini(&game_dir.join(paths::PKP_INI)).get("account", "uid").unwrap_or_default();
    (save, account_key_of(&uid))
}

/// A .meta as the runtime's create_save writes it.
pub(super) fn meta_text(key: &str) -> String {
    let attr = format!("{}{}{}01{}", app_hex(), key, "00".repeat(8), "00".repeat(31));
    format!("size={0}\njournal={0}\nowner={1:x}\nattr={2}\n", ACCOUNT_SAVE_SIZE, PROGRAM_ID, attr)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_folder_names_of_the_runtime() {
        assert_eq!(account_key_of(""), "010000000000000070636552484e4341");
        assert_eq!(uid_key("00112233445566778899aabbccddeeff").unwrap(), "7766554433221100ffeeddccbbaa9988");
        assert_eq!(uid_key("short"), None);
    }
}
