// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Saves: players, import and export, copies.

use super::keyboard::{Entry, Keys};
use super::overlay::{Answer, Overlay, Shown};
use super::picker::Picker;
use super::{widgets, Cx, Page, Tab};
use crate::i18n::{t, tf};
use crate::jobs::{Loader, Outcome};
use crate::players::backup::{self, Copy, Kind, Plan};
use crate::players::import::{self, Found};
use crate::players::list::{self, Players, Profile};
use crate::players::export;
use crate::{paths, platform, timefmt, Error, Result};
use eframe::egui;
use std::path::PathBuf;

/// The longest name of a player.
const NAME: usize = 24;
/// Copies shown before "Show all".
const FEW: usize = 6;

#[derive(Clone)]
pub(super) enum Tag {
    Add,
    Rename(String),
    Remove(String),
    Restore(String),
    Import(Option<PathBuf>),
    ImportFolder,
    ImportZip,
    Export,
}

#[derive(Clone)]
pub(super) struct Data {
    pub players: Result<Players>,
    pub copies: Result<Vec<Copy>>,
    pub plan: Result<Plan>,
    pub sources: Result<Vec<Found>>,
}

#[derive(Default)]
pub struct SavesPage {
    pub(super) data: Option<Loader<Data>>,
    pub(super) overlay: Overlay<Tag>,
    all_copies: bool,
}

impl SavesPage {
    fn load(&mut self, cx: &mut Cx) {
        let dir = cx.game_dir.clone();
        self.data = Some(Loader::start(cx.wake(), move || Data {
            players: list::load(&dir),
            copies: backup::list(&dir),
            plan: backup::plan(&dir),
            sources: import::sources(),
        }));
    }

    fn players(&mut self, ui: &mut egui::Ui, cx: &mut Cx, players: &Players, free: bool) {
        for p in &players.profiles {
            ui.horizontal_wrapped(|ui| self.player(ui, cx, p, p.id == players.active, players.profiles.len() > 1, free));
        }
        if widgets::button_if(ui, free, t("saves.add_player")).clicked() {
            self.overlay.write(Tag::Add, Entry::new(t("saves.player_name"), "", Keys::Text, NAME));
        }
        widgets::note(ui, t("saves.players_note"));
    }

    fn player(&mut self, ui: &mut egui::Ui, cx: &mut Cx, p: &Profile, active: bool, several: bool, free: bool) {
        ui.label(egui::RichText::new(&p.name).strong());
        if active {
            widgets::note(ui, t("saves.active"));
        } else if widgets::button_if(ui, free, t("saves.use")).clicked() {
            cx.ok(list::select(&cx.game_dir, &p.id));
            self.load(cx);
        }
        if widgets::button_if(ui, free, t("saves.rename")).clicked() {
            self.overlay.write(Tag::Rename(p.id.clone()), Entry::new(t("saves.player_name"), p.name.clone(), Keys::Text, NAME));
        }
        if several && !active && !p.is_first() && widgets::button_if(ui, free, t("saves.remove")).clicked() {
            self.overlay.sure(Tag::Remove(p.id.clone()), tf("saves.remove_question", &[("name", &p.name)]), t("saves.remove"));
        }
    }

    fn copy_now(&mut self, cx: &mut Cx) {
        if let Some(made) = cx.ok(backup::make(&cx.game_dir, Kind::ByHand)) {
            cx.say(t(match made {
                Some(_) => "saves.copied",
                None if backup::has_save(&cx.game_dir) => "saves.no_change",
                None => "saves.no_save",
            }));
            self.load(cx);
        }
    }

    fn copies(&mut self, ui: &mut egui::Ui, cx: &mut Cx, copies: &[Copy], free: bool) {
        if widgets::button_if(ui, free, t("saves.copy_now")).clicked() {
            self.copy_now(cx);
        }
        if copies.is_empty() {
            widgets::note(ui, t("saves.no_copies"));
        }
        let shown = if self.all_copies { copies.len() } else { FEW };
        for copy in copies.iter().take(shown) {
            ui.horizontal_wrapped(|ui| {
                let when = timefmt::human(copy.at);
                if widgets::button_if(ui, free, t("saves.restore")).clicked() {
                    self.overlay.sure(Tag::Restore(copy.name.clone()), tf("saves.restore_question", &[("time", &when)]), t("saves.restore"));
                }
                let kind = t(match copy.kind {
                    Kind::Timed => "saves.kind_timed",
                    Kind::AfterPlay => "saves.kind_after_play",
                    Kind::ByHand => "saves.kind_by_hand",
                    Kind::Before => "saves.kind_before",
                });
                ui.label(&when);
                widgets::note(ui, &format!("{} - {kind} - {:.1} MB", copy.player, copy.bytes as f64 / 1e6));
            });
        }
        if copies.len() > FEW && widgets::button(ui, t(if self.all_copies { "saves.fewer" } else { "saves.all" })).clicked() {
            self.all_copies = !self.all_copies;
        }
    }

    fn plan(&mut self, ui: &mut egui::Ui, cx: &mut Cx, plan: Plan) {
        let mut wanted = plan;
        let off = t("saves.never");
        let every: Vec<(u32, String)> = [0, 5, 10, 15].map(|m| (m, if m == 0 { off.into() } else { tf("saves.minutes", &[("count", &m)]) })).into();
        let every: Vec<(u32, &str)> = every.iter().map(|(m, s)| (*m, s.as_str())).collect();
        if let Some(m) = widgets::options(ui, t("saves.while_playing"), &plan.every, &every) {
            wanted.every = m;
        }
        widgets::switch(ui, &mut wanted.after_play, t("saves.after_play"));
        let keep = [(5, "5"), (10, "10"), (20, "20"), (50, "50")];
        if let Some(n) = widgets::options(ui, t("saves.keep"), &plan.keep, &keep) {
            wanted.keep = n;
        }
        if wanted != plan {
            cx.ok(backup::set_plan(&cx.game_dir, wanted));
            self.load(cx);
        }
    }

    fn moving(&mut self, ui: &mut egui::Ui, cx: &mut Cx, sources: &Result<Vec<Found>>, free: bool) {
        widgets::note(ui, t("saves.import_note"));
        match sources {
            Ok(found) => {
                for f in found {
                    let text = tf("saves.import_from", &[("program", &f.program)]);
                    if widgets::button_if(ui, free, &text).clicked() {
                        let question = tf("saves.import_question", &[("source", &f.path.display())]);
                        self.overlay.sure(Tag::Import(Some(f.path.clone())), question, t("saves.import"));
                    }
                }
            }
            Err(e) => widgets::problem(ui, &e.text()),
        }
        ui.horizontal_wrapped(|ui| {
            if widgets::button_if(ui, free, t("saves.import_folder")).clicked() {
                self.overlay.pick(Tag::ImportFolder, Picker::folder(t("saves.import_folder"), None));
            }
            if widgets::button_if(ui, free, t("saves.import_zip")).clicked() {
                self.overlay.pick(Tag::ImportZip, Picker::file(t("saves.import_zip"), &["zip"], dirs::download_dir()));
            }
            if widgets::button_if(ui, free, t("saves.export")).clicked() {
                self.overlay.pick(Tag::Export, Picker::folder(t("saves.export_to"), dirs::download_dir()));
            }
        });
        if widgets::button(ui, t("saves.open_folder")).clicked() {
            let folder = paths::save_dir(&cx.game_dir);
            let opened = platform::open_path(&folder).map_err(|e| Error::new("error.no_folder").with("folder", folder.display()).detail(e));
            cx.ok(opened);
        }
    }

    pub(super) fn answer(&mut self, cx: &mut Cx, tag: Tag, answer: Answer) {
        let dir = cx.game_dir.clone();
        match (tag, answer) {
            (Tag::Add, Answer::Text(name)) if !name.is_empty() => {
                cx.ok(list::add(&dir, &name));
            }
            (Tag::Rename(id), Answer::Text(name)) if !name.is_empty() => {
                cx.ok(list::rename(&dir, &id, &name));
            }
            (Tag::Remove(id), Answer::Yes) => {
                cx.ok(list::remove(&dir, &id));
            }
            (Tag::Restore(name), Answer::Yes) => {
                if cx.ok(backup::restore(&dir, &name)).is_some() {
                    cx.say(t("saves.restored"));
                }
            }
            (Tag::Import(Some(source)), Answer::Yes) => cx.start_job("saves.import_job", move |job| import::import(job, &dir, &source)),
            (Tag::ImportFolder | Tag::ImportZip, Answer::Path(source)) => {
                let question = tf("saves.import_question", &[("source", &source.display())]);
                self.overlay.sure(Tag::Import(Some(source)), question, t("saves.import"));
            }
            (Tag::Export, Answer::Path(folder)) => cx.start_job("saves.export_job", move |job| {
                let file = export::export(job, &dir, &folder)?;
                Ok(tf("saves.exported", &[("file", &file.display())]))
            }),
            _ => (),
        }
        self.load(cx);
    }
}

impl Page for SavesPage {
    fn opened(&mut self, cx: &mut Cx) {
        self.load(cx);
    }

    fn job_ended(&mut self, cx: &mut Cx, _title: &'static str, _outcome: &Outcome) {
        self.load(cx);
    }

    fn back(&mut self, _cx: &mut Cx) -> bool {
        self.overlay.back()
    }

    fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        match self.overlay.show(ui, cx) {
            Shown::Asking => return,
            Shown::Answered(tag, answer) => self.answer(cx, tag, answer),
            Shown::Page => (),
        }
        widgets::heading(ui, Tab::Saves.name());
        let Some(data) = self.data.as_ref().and_then(Loader::get) else { return widgets::note(ui, t("ui.reading")) };
        let free = !cx.busy() && cx.game.is_none();
        if cx.game.is_some() {
            widgets::note(ui, t("saves.game_running"));
        }
        widgets::section(ui, t("saves.players"), |ui| match &data.players {
            Ok(players) => self.players(ui, cx, players, free),
            Err(e) => widgets::problem(ui, &e.text()),
        });
        widgets::section(ui, t("saves.move"), |ui| self.moving(ui, cx, &data.sources, free));
        widgets::section(ui, t("saves.copies"), |ui| match &data.copies {
            Ok(copies) => self.copies(ui, cx, copies, free),
            Err(e) => widgets::problem(ui, &e.text()),
        });
        widgets::section(ui, t("saves.automatic"), |ui| match &data.plan {
            Ok(plan) => self.plan(ui, cx, *plan),
            Err(e) => widgets::problem(ui, &e.text()),
        });
    }
}

#[cfg(test)]
#[path = "saves_tests.rs"]
mod tests;
