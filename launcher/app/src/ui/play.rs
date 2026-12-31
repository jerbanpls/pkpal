// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Play: the player, the big button, what is missing before it, on a card in the garden.

use super::{widgets, Cx, Page, Tab};
use crate::build::setup::{self, Stage};
use crate::i18n::{t, tf};
use crate::jobs::{Loader, Outcome};
use crate::play::start::{self, Exit, Running};
use crate::players::list::{self, Players};
use crate::{paths, platform, Result};
use eframe::egui::{self, ViewportCommand};
use std::sync::mpsc::{self, Receiver};

const CARD_WIDTH: f32 = 520.0;

#[derive(Clone)]
pub(super) struct Data {
    pub stage: Result<Stage>,
    pub players: Result<Players>,
}

#[derive(Default)]
pub struct PlayPage {
    pub(super) data: Option<Loader<Data>>,
    /// The saves are in iCloud Drive.
    pub(super) icloud: Option<Loader<bool>>,
    /// The last game stopped with an error: say so and offer the way to the logs.
    pub(super) crashed: bool,
    /// The game from the job that starts it.
    pub(super) starting: Option<Receiver<Running>>,
    /// The game has ended, and this page was not looked at since.
    pub(super) returns: bool,
}

impl PlayPage {
    fn load(&mut self, cx: &mut Cx) {
        let (dir, cfg) = (cx.game_dir.clone(), cx.cfg.clone());
        self.data = Some(Loader::start(cx.wake(), move || Data { stage: setup::stage(&dir, &cfg), players: list::load(&dir) }));
        let dir = cx.game_dir.clone();
        self.icloud = Some(Loader::start(cx.wake(), move || platform::in_icloud(&paths::save_dir(&dir))));
    }

    fn start(&mut self, cx: &mut Cx) {
        let request = start::Request { game_dir: cx.game_dir.clone(), cfg: cx.cfg.clone(), profile: None };
        let wake = cx.wake();
        let (started, game) = mpsc::channel();
        (self.crashed, self.starting) = (false, Some(game));
        cx.start_job("play.starting", move |job| {
            let _ = started.send(start::start(&request, &|| job.check(), Box::new(wake))?);
            Ok(String::new())
        });
    }

    fn welcome(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        widgets::heading(ui, Tab::Play.name());
        let Some(data) = self.data.as_ref().and_then(Loader::get) else { return widgets::note(ui, t("ui.reading")) };
        match &data.players {
            Ok(players) => self.players(ui, cx, players),
            Err(e) => widgets::problem(ui, &e.text()),
        }
        ui.add_space(6.0);
        if cx.game.is_some() {
            widgets::great_button(ui, false, t("play.running"));
        } else {
            match &data.stage {
                Ok(stage @ (Stage::Ready | Stage::Playable)) => {
                    if *stage == Stage::Playable {
                        widgets::note(ui, t("play.rest_note"));
                    }
                    if widgets::great_button(ui, !cx.busy(), t("play.play")).clicked() {
                        self.start(cx);
                    }
                }
                Ok(stage) => {
                    let (note, button) = match stage {
                        Stage::Update { .. } => ("play.needs_update", "play.finish_update"),
                        Stage::Unfinished => ("play.unfinished", "play.set_up"),
                        _ => ("play.needs_setup", "play.set_up"),
                    };
                    ui.label(t(note));
                    if widgets::great_button(ui, true, t(button)).clicked() {
                        cx.go(Tab::Setup);
                    }
                }
                Err(e) => {
                    widgets::problem(ui, &e.text());
                    if widgets::great_button(ui, true, t("play.set_up")).clicked() {
                        cx.go(Tab::Setup);
                    }
                }
            }
        }
        if self.icloud.as_ref().and_then(Loader::get) == Some(true) {
            let names: [(&str, &dyn std::fmt::Display); 2] = [("page", &Tab::Settings.name()), ("setting", &t("settings.save_folder"))];
            widgets::problem(ui, &tf("play.icloud", &names));
            if widgets::button(ui, Tab::Settings.name()).clicked() {
                cx.go(Tab::Settings);
            }
        }
        if self.crashed {
            widgets::problem(ui, t("play.crashed"));
            if widgets::button(ui, t("play.make_report")).clicked() {
                cx.go(Tab::Settings);
            }
        }
    }

    fn players(&mut self, ui: &mut egui::Ui, cx: &mut Cx, players: &Players) {
        if players.profiles.len() < 2 {
            widgets::note(ui, &players.active().name);
            return;
        }
        let all: Vec<(String, &str)> = players.profiles.iter().map(|p| (p.id.clone(), p.name.as_str())).collect();
        let free = cx.game.is_none() && !cx.busy();
        let chosen = ui.add_enabled_ui(free, |ui| widgets::options(ui, t("play.player"), &players.active().id.clone(), &all)).inner;
        if let Some(id) = chosen {
            cx.ok(list::select(&cx.game_dir, &id));
            self.load(cx);
        }
    }
}

impl Page for PlayPage {
    fn opened(&mut self, cx: &mut Cx) {
        self.load(cx);
    }

    fn job_ended(&mut self, cx: &mut Cx, _title: &'static str, _outcome: &Outcome) {
        match self.starting.take().and_then(|game| game.try_recv().ok()) {
            Some(game) => {
                cx.game = Some(game);
                if cx.cfg.minimize_on_play {
                    cx.ctx.send_viewport_cmd(ViewportCommand::Minimized(true));
                }
            }
            None => self.load(cx),
        }
    }

    fn game_ended(&mut self, cx: &mut Cx, exit: &Exit) {
        (self.crashed, self.returns) = (!exit.well(), true);
        if cx.cfg.minimize_on_play {
            cx.ctx.send_viewport_cmd(ViewportCommand::Minimized(false));
        }
    }

    fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        // a mouse that rested over the window while the game ran has to count at the first click
        if self.returns && ui.input(|i| i.focused) {
            self.returns = false;
            if ui.input(|i| i.pointer.latest_pos()).is_none() {
                platform::wake_pointer();
            }
        }
        // a card of its own in the middle of the scene, a little under the garland
        ui.add_space(ui.ctx().screen_rect().height() * 0.09);
        widgets::column(ui, CARD_WIDTH, |ui| widgets::card(ui, |ui| self.welcome(ui, cx)));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{config::Config, fsutil::TestDir, ui::Input};

    #[test]
    fn a_start_is_a_job_and_what_stops_it_is_told() {
        let (ctx, dir) = (egui::Context::default(), TestDir::new("play-start"));
        let mut cx = Cx::new(&ctx, Config::default(), None, Input::Mouse);
        cx.game_dir = dir.to_path_buf();
        let mut page = PlayPage { crashed: true, ..PlayPage::default() };
        page.start(&mut cx);
        assert!(cx.busy() && !page.crashed);
        let (title, job) = cx.job.take().unwrap();
        while !job.finished() {
            std::thread::sleep(std::time::Duration::from_millis(5));
        }
        let outcome = job.snapshot().outcome.unwrap();
        assert!(matches!(&outcome, Outcome::Failed(e) if e.key == "play.not_set_up"), "{outcome:?}");
        page.job_ended(&mut cx, title, &outcome);
        assert!(cx.game.is_none() && page.starting.is_none());
    }

    #[test]
    fn the_game_of_the_job_is_the_one_that_runs() {
        let ctx = egui::Context::default();
        let mut cx = Cx::new(&ctx, Config::default(), None, Input::Mouse);
        let (started, game) = mpsc::channel();
        started.send(Running::default()).unwrap();
        let mut page = PlayPage { starting: Some(game), ..PlayPage::default() };
        page.job_ended(&mut cx, "play.starting", &Outcome::Done(String::new()));
        assert!(cx.game.is_some());
    }

    #[test]
    fn a_window_that_went_away_for_the_game_comes_back_after_it() {
        for minimize in [true, false] {
            let ctx = egui::Context::default();
            let mut cx = Cx::new(&ctx, Config { minimize_on_play: minimize, ..Config::default() }, None, Input::Mouse);
            let mut page = PlayPage::default();
            let out = ctx.run(egui::RawInput::default(), |_| page.game_ended(&mut cx, &Exit::default()));
            let back = out.viewport_output[&egui::ViewportId::ROOT].commands.contains(&ViewportCommand::Minimized(false));
            assert_eq!(back, minimize);
        }
    }
}
