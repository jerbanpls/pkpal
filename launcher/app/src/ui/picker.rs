// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Choosing a file or a folder. Our own list works with the pad, which a handheld's Game Mode needs; with the mouse the system's file
//! window is offered too. Folders are read in the background.

use super::{system_window, widgets, Cx, Input};
use crate::i18n::{t, tf};
use crate::jobs::Loader;
use crate::Result;
use eframe::egui::{self, Button};
use std::path::{Path, PathBuf};

/// More than this is not listed; the player is told how many are missing.
const SHOWN: usize = 300;

#[derive(Clone, Default)]
struct Listing {
    folders: Vec<String>,
    files: Vec<String>,
    /// Entries beyond `SHOWN`.
    more: usize,
    /// Folders that lead elsewhere: the home folder, Downloads, drives.
    places: Vec<PathBuf>,
    unreadable: bool,
}

pub struct Picker {
    title: String,
    /// None: a folder is wanted.
    extensions: Option<&'static [&'static str]>,
    dir: PathBuf,
    /// Where it began: B goes up until here, then leaves.
    start: PathBuf,
    listing: Option<Loader<Listing>>,
    /// The system's file window while it is open.
    system: Option<Loader<Result<Option<PathBuf>>>>,
}

fn home() -> PathBuf {
    dirs::home_dir().unwrap_or_else(|| PathBuf::from("."))
}

impl Picker {
    pub fn folder(title: impl Into<String>, start: Option<PathBuf>) -> Picker {
        Picker::new(title, None, start)
    }

    pub fn file(title: impl Into<String>, extensions: &'static [&'static str], start: Option<PathBuf>) -> Picker {
        Picker::new(title, Some(extensions), start)
    }

    fn new(title: impl Into<String>, extensions: Option<&'static [&'static str]>, start: Option<PathBuf>) -> Picker {
        let dir = start.filter(|p| !p.as_os_str().is_empty()).unwrap_or_else(home);
        Picker { title: title.into(), extensions, start: dir.clone(), dir, listing: None, system: None }
    }

    fn open(&mut self, dir: PathBuf) {
        self.dir = dir;
        self.listing = None;
    }

    /// B: to the folder above, as far as where it began. False: nothing left to go back to.
    pub fn up(&mut self) -> bool {
        match self.dir.parent().filter(|_| self.dir != self.start && self.dir.starts_with(&self.start)) {
            Some(parent) => {
                self.open(parent.to_path_buf());
                true
            }
            None => false,
        }
    }

    pub fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) -> Option<Option<PathBuf>> {
        if let Some(chosen) = self.system.as_ref().and_then(Loader::get) {
            self.system = None;
            // told when there is none; the list here goes on
            if let Some(Some(chosen)) = cx.ok(chosen) {
                return Some(Some(chosen));
            }
        }
        let listing = self.listing.get_or_insert_with(|| {
            let (dir, extensions) = (self.dir.clone(), self.extensions);
            Loader::start(cx.wake(), move || read(&dir, extensions))
        });
        let listing = listing.get();
        widgets::heading(ui, &self.title);
        widgets::note(ui, &self.dir.display().to_string());
        let (mut done, mut go) = (None, None);
        ui.horizontal_wrapped(|ui| {
            if widgets::button(ui, t("ui.cancel")).clicked() {
                done = Some(None);
            }
            if self.extensions.is_none() && widgets::button(ui, t("picker.use_folder")).clicked() {
                done = Some(Some(self.dir.clone()));
            }
            if cx.input == Input::Mouse && widgets::button_if(ui, self.system.is_none(), t("picker.system")).clicked() {
                let (title, extensions, dir) = (self.title.clone(), self.extensions, self.dir.clone());
                self.system = Some(Loader::start(cx.wake(), move || system_window::ask(&title, extensions, &dir)));
            }
        });
        let Some(listing) = listing else {
            widgets::note(ui, t("ui.reading"));
            return done;
        };
        ui.horizontal_wrapped(|ui| {
            if let Some(parent) = self.dir.parent() {
                if widgets::button(ui, t("picker.up")).clicked() {
                    go = Some(parent.to_path_buf());
                }
            }
            for place in &listing.places {
                let name = place.file_name().map_or_else(|| place.display().to_string(), |n| n.to_string_lossy().into_owned());
                if widgets::button(ui, &name).clicked() {
                    go = Some(place.clone());
                }
            }
        });
        if listing.unreadable {
            widgets::note(ui, t("picker.unreadable"));
        } else if listing.folders.is_empty() && listing.files.is_empty() {
            widgets::note(ui, t("picker.empty"));
        }
        let width = ui.available_width();
        let entry = |ui: &mut egui::Ui, text: String| {
            let response = ui.add(Button::new(text).truncate().min_size(egui::vec2(width, 0.0)));
            widgets::focusable(ui, response).clicked()
        };
        for name in &listing.folders {
            if entry(ui, format!("{name}/")) {
                go = Some(self.dir.join(name));
            }
        }
        for name in &listing.files {
            if entry(ui, name.clone()) {
                done = Some(Some(self.dir.join(name)));
            }
        }
        if listing.more > 0 {
            widgets::note(ui, &tf("picker.more", &[("count", &listing.more)]));
        }
        if let Some(dir) = go {
            self.open(dir);
            cx.ctx.request_repaint();
        }
        done
    }
}

fn places() -> Vec<PathBuf> {
    let mut places: Vec<PathBuf> = [dirs::home_dir(), dirs::download_dir()].into_iter().flatten().collect();
    places.extend(["/run/media", "/Volumes"].map(PathBuf::from));
    // drive letters; on a system without them none of these exists
    places.extend((b'A'..=b'Z').map(|letter| PathBuf::from(format!("{}:\\", letter as char))).filter(|p| p.is_absolute()));
    places.retain(|p| p.is_dir());
    places
}

fn read(dir: &Path, extensions: Option<&[&str]>) -> Listing {
    let mut listing = Listing { places: places(), ..Listing::default() };
    let Ok(entries) = std::fs::read_dir(dir) else { return Listing { unreadable: true, ..listing } };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        if name.starts_with('.') {
            continue;
        }
        let path = entry.path();
        if path.is_dir() {
            listing.folders.push(name);
        } else if extensions.is_some_and(|wanted| wanted.iter().any(|w| path.extension().is_some_and(|e| e.eq_ignore_ascii_case(w)))) {
            listing.files.push(name);
        }
    }
    listing.folders.sort_by_key(|n| n.to_lowercase());
    listing.files.sort_by_key(|n| n.to_lowercase());
    let all = listing.folders.len() + listing.files.len();
    listing.folders.truncate(SHOWN);
    listing.files.truncate(SHOWN - listing.folders.len());
    listing.more = all - listing.folders.len() - listing.files.len();
    listing
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fsutil::TestDir;

    #[test]
    fn only_folders_and_wanted_files_are_listed() {
        let dir = TestDir::new("picker");
        for folder in ["b", "A", ".hidden"] {
            std::fs::create_dir(dir.join(folder)).unwrap();
        }
        for file in ["game.NUP", "notes.txt", ".x.nup"] {
            std::fs::write(dir.join(file), "").unwrap();
        }
        let listed = read(&dir.join(""), Some(&["nup", "nx"]));
        assert_eq!((listed.folders, listed.files), (vec!["A".to_string(), "b".to_string()], vec!["game.NUP".to_string()]));
        assert!(read(&dir.join(""), None).files.is_empty());
        assert!(read(&dir.join("missing"), None).unreadable);
    }

    #[test]
    fn without_a_system_window_the_player_is_told_and_the_list_stays() {
        let ctx = egui::Context::default();
        crate::ui::look::install_fonts(&ctx);
        let mut cx = Cx::new(&ctx, crate::config::Config::default(), None, Input::Mouse);
        let mut picker = Picker::folder("Choose", Some(PathBuf::from("/")));
        picker.system = Some(Loader::start(|| (), || Err(crate::Error::new("picker.no_system"))));
        while picker.system.as_ref().is_some_and(|s| s.get().is_none()) {
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
        let mut left = false;
        let _ = ctx.run(Default::default(), |ctx| {
            egui::CentralPanel::default().show(ctx, |ui| left |= picker.show(ui, &mut cx).is_some());
        });
        assert!(!left && picker.system.is_none());
        assert_eq!(cx.notice.unwrap().text, t("picker.no_system"));
    }

    #[test]
    fn back_goes_up_as_far_as_it_began() {
        let mut picker = Picker::folder("", Some(PathBuf::from("/a")));
        picker.open(PathBuf::from("/a/b/c"));
        assert!(picker.up() && picker.up() && !picker.up());
        assert_eq!(picker.dir, PathBuf::from("/a"));
        picker.open(PathBuf::from("/elsewhere/x"));
        assert!(!picker.up());
    }
}
