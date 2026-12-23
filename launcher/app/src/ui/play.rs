// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Play: the player, the big button, what is missing before it, on a card in the garden.

use super::{widgets, Cx, Page, Tab};
use crate::build::setup::{self, Stage};
use crate::i18n::t;
use crate::jobs::{Loader, Outcome};
use crate::play::start::{self, Exit};
use crate::players::list::{self, Players};
use crate::Result;
use eframe::egui::{self, ViewportCommand};

const CARD_WIDTH: f32 = 520.0;

#[derive(Clone)]
pub(super) struct Data {
    pub stage: Result<Stage>,
    pub players: Result<Players>,
}

#[derive(Default)]
pub struct PlayPage {
    pub(super) data: Option<Loader<Data>>,
    /// The last game stopped with an error: offer the way to the logs.
    pub(super) crashed: bool,
}

impl PlayPage {
    fn load(&mut self, cx: &mut Cx) {
        let (dir, cfg) = (cx.game_dir.clone(), cx.cfg.clone());
        self.data = Some(Loader::start(cx.wake(), move || Data { stage: setup::stage(&dir, &cfg), players: list::load(&dir) }));
    }

    fn start(&mut self, cx: &mut Cx) {
        let request = start::Request { game_dir: cx.game_dir.clone(), cfg: cx.cfg.clone(), profile: None };
        let wake = cx.wake();
        if let Some(game) = cx.ok(start::start(&request, Box::new(wake))) {
            self.crashed = false;
            cx.game = Some(game);
            if cx.cfg.minimize_on_play {
                cx.ctx.send_viewport_cmd(ViewportCommand::Minimized(true));
            }
        }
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
                Ok(Stage::Ready) => {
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
        if self.crashed && widgets::button(ui, t("play.make_report")).clicked() {
            cx.go(Tab::Settings);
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
        self.load(cx);
    }

    fn game_ended(&mut self, _cx: &mut Cx, exit: &Exit) {
        self.crashed = !exit.well();
    }

    fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        // a card of its own in the middle of the scene, a little under the garland
        ui.add_space(ui.ctx().screen_rect().height() * 0.09);
        widgets::column(ui, CARD_WIDTH, |ui| widgets::card(ui, |ui| self.welcome(ui, cx)));
    }
}
