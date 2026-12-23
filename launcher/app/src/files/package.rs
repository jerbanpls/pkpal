// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! What a package format (.nup, .nx) answers to the unpacker, and what both formats share.

use std::collections::BTreeMap;
use std::fmt;
use std::io::{self, BufRead, BufReader, ErrorKind, Read, Write};
use std::path::{Component, Path};

/// `cancel` is asked once for each piece of a file of this size.
const PIECE: usize = 256 << 10;

/// The game's program id.
pub(crate) const PROGRAM_ID: u64 = 0x0400_A3A0_1EE4_C000;
pub const CANCELLED: &str = "Unpacking was cancelled.";

/// A base game or an update of a package that has an ExeFS.
#[derive(Clone, Copy)]
pub struct Program {
    pub update: bool,
    pub version: u32,
    /// The package's own handle for it.
    pub id: usize,
}

/// What a package format answers. Files are named by the format's own index; a path is relative, with '/', and made
/// of names that passed `checked_name`.
pub trait Package {
    /// ".nup" or ".nx", for the player's messages.
    fn label(&self) -> &'static str;
    /// Names this very file: a finished unpack with the same stamp is reused.
    fn stamp(&self) -> String;
    fn programs(&self) -> Vec<Program>;
    fn exefs(&self, p: &Program) -> Result<Vec<(String, usize)>, String>;
    /// The program's RomFS as the game needs it: whole, with what an update leaves to the base game under it.
    fn romfs(&self, p: &Program) -> Result<BTreeMap<String, usize>, String>;
    /// The RomFS files of every add-on: (title id, files).
    fn add_ons(&self) -> Result<Vec<(u64, Vec<(String, usize)>)>, String>;
    fn size(&self, file: usize) -> u64;
    fn sha256(&self, file: usize) -> [u8; 32];
    /// Writes the file's bytes to `w`, never more than `size(file)` + 1 of them (guards against decompression bombs).
    fn read(&mut self, file: usize, name: &str, w: &mut dyn Write, cancel: &dyn Fn() -> bool) -> Result<(), String>;
}

/// `n` when it is a plain file name on every system, for a package named `label`.
pub fn checked_name<'a>(n: &'a str, label: &str) -> Result<&'a str, String> {
    let mut parts = Path::new(n).components();
    let one_name = matches!((parts.next(), parts.next()), (Some(Component::Normal(name)), None) if name == n);
    // what this system allows in a name but another one does not
    let portable = !n.chars().any(|c| matches!(c, '\0'..='\x1F' | '\\' | '/' | ':' | '<' | '>' | '"' | '|' | '?' | '*'));
    if one_name && portable {
        Ok(n)
    } else {
        Err(format!("This {label} holds a file with a name that cannot be used here: {n:?}."))
    }
}

/// Copies `r` to its end into `w`. `name` and `label` (the file, the package) are for the messages.
pub fn copy(r: impl Read, w: &mut dyn Write, cancel: &dyn Fn() -> bool, name: &str, label: &str) -> Result<(), String> {
    let mut r = BufReader::with_capacity(PIECE, r);
    while !cancel() {
        let piece = match r.fill_buf() {
            Ok([]) => return Ok(()),
            Ok(piece) => piece,
            Err(e) if e.kind() == ErrorKind::Interrupted => continue,
            Err(e) => return Err(format!("Cannot read {name} from the {label}: {e}")),
        };
        w.write_all(piece).map_err(cannot("write", name))?;
        let length = piece.len();
        r.consume(length);
    }
    Err(CANCELLED.into())
}

/// The message for a file or folder that something could not be done with, for `map_err`.
pub(crate) fn cannot(what: &'static str, name: impl fmt::Display) -> impl Fn(io::Error) -> String {
    let hint = if what == "write" { " (disk full or blocked?)" } else { "" };
    move |e| format!("Cannot {what} {name}{hint}: {e}")
}
