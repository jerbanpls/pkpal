// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The Help part of Settings: logs for a report, repair, Steam and the application menu, new versions, about.

use super::overlay::{Answer, Overlay, Shown};
use super::picker::Picker;
use super::{widgets, Cx};
use crate::care::repair::{self, Repair};
use crate::care::update::{self, Release};
use crate::care::{logs, menu, steam};
use crate::i18n::{t, tf};
use crate::jobs::Loader;
use crate::{paths, platform, Error, Result};
use eframe::egui;

#[derive(Clone)]
pub(super) enum Tag {
    Logs,
    Repair(Repair),
}

#[derive(Clone)]
pub(super) struct Data {
    pub steam: Result<steam::Status>,
    pub menu: Result<Option<bool>>,
}

#[derive(Default)]
pub(super) struct Help {
    pub(super) data: Option<Loader<Data>>,
    overlay: Overlay<Tag>,
    /// The answer to "Check for a new version".
    pub(super) release: Option<Loader<Result<Option<Release>>>>,
}

impl Help {
    pub(super) fn load(&mut self, cx: &mut Cx) {
        let dir = cx.game_dir.clone();
        Loader::again(&mut self.data, cx.wake(), move || Data { steam: steam::status(&dir), menu: menu::present() });
    }

    pub(super) fn back(&mut self) -> bool {
        self.overlay.back()
    }

    /// True: a question of this part has the page's place.
    pub(super) fn asking(&mut self, ui: &mut egui::Ui, cx: &mut Cx) -> bool {
        match self.overlay.show(ui, cx) {
            Shown::Asking => true,
            Shown::Page => false,
            Shown::Answered(tag, answer) => {
                self.answer(cx, tag, answer);
                false
            }
        }
    }

    pub(super) fn answer(&mut self, cx: &mut Cx, tag: Tag, answer: Answer) {
        let dir = cx.game_dir.clone();
        match (tag, answer) {
            (Tag::Logs, Answer::Path(folder)) => cx.start_job("help.logs_job", move |job| {
                let file = logs::collect(job, &dir, &folder)?;
                Ok(tf("help.logs_done", &[("file", &file.display())]))
            }),
            (Tag::Repair(what), Answer::Yes) => {
                if let Some(copy) = cx.ok(repair::run(&dir, what)) {
                    cx.say(match copy {
                        Some(folder) => tf("help.repaired", &[("folder", &folder.display())]),
                        None => t("help.nothing_to_do").into(),
                    });
                }
            }
            _ => (),
        }
    }

    pub(super) fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        let data = self.data.as_ref().and_then(Loader::get);
        let free = !cx.busy() && cx.game.is_none();
        widgets::section(ui, t("help.title"), |ui| {
            widgets::note(ui, t("help.logs_note"));
            if widgets::button_if(ui, !cx.busy(), t("help.logs")).clicked() {
                self.overlay.pick(Tag::Logs, Picker::folder(t("help.logs_to"), dirs::download_dir()));
            }
            widgets::note(ui, t("help.repair_note"));
            ui.horizontal_wrapped(|ui| {
                for (what, button, question) in [
                    (Repair::GameSettings, "help.reset_settings", "help.reset_settings_question"),
                    (Repair::Controls, "help.reset_controls", "help.reset_controls_question"),
                    (Repair::Caches, "help.clear_caches", "help.clear_caches_question"),
                ] {
                    if widgets::button_if(ui, free, t(button)).clicked() {
                        self.overlay.sure(Tag::Repair(what), t(question).into(), t(button));
                    }
                }
            });
        });
        if let Some(data) = &data {
            widgets::section(ui, t("help.shortcuts"), |ui| self.shortcuts(ui, cx, data));
        }
        widgets::section(ui, t("help.updates"), |ui| self.updates(ui, cx));
        widgets::section(ui, t("help.about"), |ui| {
            ui.label(tf("help.version", &[("version", &env!("CARGO_PKG_VERSION"))]));
            widgets::note(ui, t("help.licence"));
            if widgets::button(ui, t("help.project_page")).clicked() {
                let opened = platform::open_url(paths::PROJECT).map_err(|e| Error::new("help.no_browser").with("page", paths::PROJECT).detail(e));
                cx.ok(opened);
            }
        });
    }

    fn shortcuts(&mut self, ui: &mut egui::Ui, cx: &mut Cx, data: &Data) {
        match &data.steam {
            Ok(steam::Status::NoSteam) => (),
            Ok(steam::Status::Running) => widgets::note(ui, t("help.close_steam")),
            Ok(status) => {
                let present = *status == steam::Status::Present;
                ui.horizontal_wrapped(|ui| {
                    if widgets::button(ui, t(if present { "help.steam_update" } else { "help.steam_add" })).clicked() {
                        if cx.ok(steam::add(&cx.game_dir, cx.cfg.icon)).is_some() {
                            cx.say(t("help.steam_added"));
                        }
                        self.load(cx);
                    }
                    if present && widgets::button(ui, t("help.steam_remove")).clicked() {
                        cx.ok(steam::remove());
                        self.load(cx);
                    }
                });
            }
            Err(e) => widgets::problem(ui, &e.text()),
        }
        match &data.menu {
            Ok(None) => (),
            Ok(Some(present)) => {
                if widgets::button(ui, t(if *present { "help.menu_remove" } else { "help.menu_add" })).clicked() {
                    cx.ok(if *present { menu::remove() } else { menu::add(cx.cfg.icon) });
                    self.load(cx);
                }
            }
            Err(e) => widgets::problem(ui, &e.text()),
        }
    }

    fn updates(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        if paths::managed() {
            return widgets::note(ui, t("help.managed"));
        }
        let mut on = cx.cfg.update_check;
        if widgets::switch(ui, &mut on, t("help.check_at_start")).changed() {
            cx.change(|cfg| cfg.update_check = on);
        }
        widgets::note(ui, t("help.updates_note"));
        if widgets::button(ui, t("help.check_now")).clicked() {
            self.release = Some(Loader::start(cx.wake(), update::check));
        }
        let Some(found) = &self.release else { return };
        match found.get() {
            None => widgets::note(ui, t("ui.reading")),
            Some(Err(e)) => widgets::problem(ui, &e.text()),
            Some(Ok(None)) => widgets::note(ui, t("help.newest")),
            Some(Ok(Some(release))) => {
                ui.label(tf("help.new_version", &[("version", &release.version)]));
                ui.horizontal_wrapped(|ui| {
                    if widgets::button(ui, t("help.what_is_new")).clicked() {
                        let opened = platform::open_url(&release.page).map_err(|e| Error::new("help.no_browser").with("page", &release.page).detail(e));
                        cx.ok(opened);
                    }
                    if widgets::button_if(ui, !cx.busy(), t("help.install")).clicked() {
                        cx.start_job("help.update_job", move |job| {
                            update::install(job, &release)?;
                            Ok(t("help.installed").into())
                        });
                    }
                });
            }
        }
    }
}
