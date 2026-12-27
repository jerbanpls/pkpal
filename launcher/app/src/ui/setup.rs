// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Set up: choose the game files, the checks, one button.

use super::overlay::{Answer, Overlay, Shown};
use super::picker::Picker;
use super::{rest, widgets, Cx, Page, Tab};
use crate::build::checks::{self, Level, Report};
use crate::build::setup::{self, Request, Stage};
use crate::build::shaders::{self, Spare};
use crate::config;
use crate::files::scan::{self, GameFiles, Kind};
use crate::i18n::{t, tf};
use crate::jobs::{Loader, Outcome};
use crate::{paths, Result};
use eframe::egui;
use std::path::PathBuf;

/// More packages found beside the launcher than this are left to the file list.
const OFFERED: usize = 3;

#[derive(Clone)]
pub(super) enum Tag {
    File,
    Folder,
    GameFolder,
    /// The game folder, asked after taking over an earlier build's settings.
    Earlier,
}

#[derive(Clone)]
pub(super) struct State {
    pub stage: Result<Stage>,
    pub candidates: Vec<PathBuf>,
    pub spare: Result<Spare>,
    pub earlier: Option<PathBuf>,
}

#[derive(Default)]
pub struct SetupPage {
    pub(super) state: Option<Loader<State>>,
    /// Slow (it loads the graphics driver), so it is read beside the rest.
    pub(super) checks: Option<Loader<Result<Report>>>,
    pub(super) chosen: Option<(PathBuf, Loader<Result<GameFiles>>)>,
    pub(super) overlay: Overlay<Tag>,
}

fn size(bytes: u64) -> String {
    format!("{:.1} GB", bytes as f64 / 1e9)
}

impl SetupPage {
    fn load(&mut self, cx: &mut Cx) {
        let (dir, cfg) = (cx.game_dir.clone(), cx.cfg.clone());
        self.state = Some(Loader::start(cx.wake(), move || {
            let new = cfg.dump_dir.is_empty() && cfg.game_dir.is_empty();
            State {
                stage: setup::stage(&dir, &cfg),
                candidates: scan::candidates().into_iter().take(OFFERED).collect(),
                spare: shaders::spare(&dir),
                earlier: new.then(config::earlier_file).flatten(),
            }
        }));
        let (dir, cfg) = (cx.game_dir.clone(), cx.cfg.clone());
        self.checks = Some(Loader::start(cx.wake(), move || checks::run(&dir, &cfg)));
    }

    fn choose(&mut self, cx: &mut Cx, path: PathBuf) {
        let theirs = path.clone();
        self.chosen = Some((path, Loader::start(cx.wake(), move || scan::check(&theirs))));
    }

    fn game_files(&mut self, ui: &mut egui::Ui, cx: &mut Cx, candidates: &[PathBuf]) {
        match &self.chosen {
            Some((path, found)) => {
                ui.label(path.display().to_string());
                match found.get() {
                    None => widgets::note(ui, t("ui.reading")),
                    Some(Err(e)) => widgets::problem(ui, &e.text()),
                    Some(Ok(files)) => {
                        let kind = t(match files.kind {
                            Kind::Nup | Kind::Nx => "setup.package",
                            Kind::Folder => "setup.unpacked",
                        });
                        widgets::note(ui, &format!("{kind} {} - {}", files.version, size(files.bytes)));
                    }
                }
            }
            None if !cx.cfg.dump_dir.is_empty() => widgets::note(ui, &tf("setup.chosen_before", &[("folder", &cx.cfg.dump_dir)])),
            None => widgets::note(ui, t("setup.choose_note")),
        }
        for path in candidates {
            let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            if widgets::button(ui, &tf("setup.use_found", &[("name", &name)])).clicked() {
                self.choose(cx, path.clone());
            }
        }
        ui.horizontal_wrapped(|ui| {
            if widgets::button(ui, t("setup.choose_file")).clicked() {
                self.overlay.pick(Tag::File, Picker::file(t("setup.choose_file"), &["nup", "nx"], dirs::download_dir()));
            }
            if widgets::button(ui, t("setup.choose_folder")).clicked() {
                self.overlay.pick(Tag::Folder, Picker::folder(t("setup.choose_folder"), None));
            }
        });
    }

    fn folder(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        ui.label(cx.game_dir.display().to_string());
        if paths::managed() {
            return widgets::note(ui, t("setup.managed"));
        }
        if widgets::button_if(ui, !cx.busy(), t("setup.change_folder")).clicked() {
            self.overlay.pick(Tag::GameFolder, Picker::folder(t("setup.game_folder"), cx.game_dir.parent().map(Into::into)));
        }
    }

    fn checks(ui: &mut egui::Ui, report: &Option<Result<Report>>) {
        match report {
            None => widgets::note(ui, t("setup.checking")),
            Some(Err(e)) => widgets::problem(ui, &e.text()),
            Some(Ok(report)) => {
                for check in &report.checks {
                    match check.level {
                        Level::Fine => ui.label(tf("setup.fine", &[("check", &check.title)])),
                        Level::Warning => ui.label(tf("setup.warning", &[("check", &check.title)])),
                        Level::Blocked => {
                            widgets::problem(ui, &tf("setup.blocked", &[("check", &check.title)]));
                            continue;
                        }
                    };
                    if !check.advice.is_empty() {
                        widgets::note(ui, &check.advice);
                    }
                }
                for check in report.checks.iter().filter(|c| c.level == Level::Blocked && !c.advice.is_empty()) {
                    widgets::note(ui, &check.advice);
                }
                if report.needed_bytes > 0 {
                    widgets::note(ui, &tf("setup.needs", &[("size", &size(report.needed_bytes))]));
                }
            }
        }
    }

    fn button(&mut self, ui: &mut egui::Ui, cx: &mut Cx, stage: &Result<Stage>, report: &Option<Result<Report>>) {
        let files_ok = match &self.chosen {
            Some((_, found)) => matches!(found.get(), Some(Ok(_))),
            None => !matches!(stage, Ok(Stage::NoFiles) | Err(_)),
        };
        let blocked = !matches!(report, Some(Ok(r)) if !r.blocked());
        let text = t(match stage {
            Ok(Stage::Unfinished | Stage::Playable) => "setup.continue",
            Ok(Stage::Update { .. }) => "setup.finish_update",
            Ok(Stage::Ready) => "setup.again",
            _ => "setup.start",
        });
        match stage {
            Ok(Stage::Ready) => widgets::note(ui, t("setup.ready")),
            Ok(Stage::Playable) => widgets::note(ui, t("play.rest_note")),
            Ok(Stage::Update { long: true }) => widgets::note(ui, t("setup.update_long")),
            Ok(Stage::Update { long: false }) => widgets::note(ui, t("setup.update_short")),
            Err(e) => widgets::problem(ui, &e.text()),
            _ => (),
        }
        if widgets::main_button(ui, files_ok && !blocked && !cx.busy() && cx.game.is_none(), text).clicked() {
            let request = Request {
                game_dir: cx.game_dir.clone(),
                source: self.chosen.as_ref().map(|(path, _)| path.clone()),
                add_on: None,
                cfg: cx.cfg.clone(),
                early: true,
            };
            cx.start_job(rest::SET_UP, move |job| setup::run(job, &request));
        }
    }

    fn spare(ui: &mut egui::Ui, cx: &mut Cx, spare: Result<Spare>) {
        let Ok(spare) = spare else { return };
        if spare.loose_bytes == 0 && spare.leftover_bytes == 0 {
            return;
        }
        widgets::note(ui, &tf("setup.spare", &[("loose", &size(spare.loose_bytes)), ("leftover", &size(spare.leftover_bytes))]));
        if widgets::button_if(ui, !cx.busy() && cx.game.is_none(), t("setup.tidy")).clicked() {
            let dir = cx.game_dir.clone();
            cx.start_job("setup.tidy_job", move |job| shaders::tidy(job, &dir));
        }
    }

    pub(super) fn answer(&mut self, cx: &mut Cx, tag: Tag, answer: Answer) {
        let Answer::Path(path) = answer else { return };
        match tag {
            Tag::File | Tag::Folder => self.choose(cx, path),
            Tag::GameFolder | Tag::Earlier => {
                cx.change(|cfg| cfg.game_dir = path.to_string_lossy().into_owned());
                self.load(cx);
            }
        }
    }

    fn take_over(&mut self, cx: &mut Cx, file: &std::path::Path) {
        let Some(old) = cx.ok(config::load_earlier(file)) else { return };
        let ask_folder = old.game_dir.is_empty();
        cx.change(|cfg| {
            cfg.dump_dir = old.dump_dir.clone();
            cfg.game_dir = old.game_dir.clone();
            cfg.gentle_build = old.gentle_build;
            cfg.minimize_on_play = old.minimize_on_play;
            cfg.update_check = old.update_check;
            cfg.cloud_islands = old.cloud_islands;
        });
        if ask_folder {
            self.overlay.pick(Tag::Earlier, Picker::folder(t("setup.earlier_folder"), None));
        }
        self.load(cx);
    }
}

impl Page for SetupPage {
    fn opened(&mut self, cx: &mut Cx) {
        self.load(cx);
    }

    /// What is known may be old now. It is read again when the page is seen, not beside the game that has just started.
    fn job_ended(&mut self, _cx: &mut Cx, _title: &'static str, _outcome: &Outcome) {
        (self.state, self.checks) = (None, None);
    }

    fn back(&mut self, _cx: &mut Cx) -> bool {
        self.overlay.back()
    }

    fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        if self.state.is_none() {
            self.load(cx);
        }
        match self.overlay.show(ui, cx) {
            Shown::Asking => return,
            Shown::Answered(tag, answer) => self.answer(cx, tag, answer),
            Shown::Page => (),
        }
        widgets::heading(ui, Tab::Setup.name());
        let Some(state) = self.state.as_ref().and_then(Loader::get) else { return widgets::note(ui, t("ui.reading")) };
        if let Some(file) = &state.earlier {
            widgets::card(ui, |ui| {
                ui.label(t("setup.earlier_note"));
                if widgets::button(ui, t("setup.earlier_use")).clicked() {
                    self.take_over(cx, file);
                }
            });
        }
        let report = self.checks.as_ref().and_then(Loader::get);
        widgets::section(ui, t("setup.files"), |ui| self.game_files(ui, cx, &state.candidates));
        widgets::section(ui, t("setup.game_folder"), |ui| self.folder(ui, cx));
        widgets::section(ui, t("setup.checks"), |ui| Self::checks(ui, &report));
        let mut gentle = cx.cfg.gentle_build;
        if widgets::switch(ui, &mut gentle, t("setup.gentle")).changed() {
            cx.change(|cfg| cfg.gentle_build = gentle);
        }
        if report.as_ref().is_some_and(|r| r.as_ref().is_ok_and(|r| r.suggest_gentle)) && !gentle {
            widgets::note(ui, t("setup.gentle_suggested"));
        }
        self.button(ui, cx, &state.stage, &report);
        Self::spare(ui, cx, state.spare.clone());
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{config::Config, fsutil::TestDir, ui::Input};

    #[test]
    fn after_a_job_the_checks_wait_until_the_page_is_seen() {
        let (ctx, dir) = (egui::Context::default(), TestDir::new("setup-page"));
        crate::ui::look::install_fonts(&ctx);
        let mut cx = Cx::new(&ctx, Config::default(), None, Input::Mouse);
        cx.game_dir = dir.to_path_buf();
        let mut page = SetupPage::default();
        page.opened(&mut cx);
        assert!(page.state.is_some() && page.checks.is_some());
        page.job_ended(&mut cx, "play.starting", &Outcome::Done(String::new()));
        assert!(page.state.is_none() && page.checks.is_none(), "the game starts now");
        let _ = ctx.run(egui::RawInput::default(), |ctx| {
            egui::CentralPanel::default().show(ctx, |ui| page.show(ui, &mut cx));
        });
        assert!(page.state.is_some() && page.checks.is_some());
    }
}
