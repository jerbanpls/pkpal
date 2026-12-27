// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The window. `ui/` draws, and calls the other folders for everything else: no page writes a file, starts a program or opens a
//! connection itself. app.rs is the frame around the pages; each page is a `Page`; `Cx` is all they share.

mod app;
pub mod cx;
pub mod look;
pub mod pad;
pub mod widgets;

mod focus;
mod garden;
mod icons;
mod help;
mod keyboard;
mod overlay;
mod picker;

mod play;
mod rest;
mod saves;
mod settings;
mod settings_gameplay;
mod setup;
mod system_window;
mod together;

pub use app::App;
pub use cx::{Cx, Input, Notice};

use crate::config::Config;
use crate::jobs::Outcome;
use crate::play::start::Exit;
use crate::{i18n, log, paths, platform, Error};
use eframe::egui;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Tab {
    Play,
    Together,
    Saves,
    Setup,
    Settings,
}

impl Tab {
    /// In the order of the window.
    pub const ALL: [Tab; 5] = [Tab::Play, Tab::Together, Tab::Saves, Tab::Setup, Tab::Settings];

    pub fn name(self) -> &'static str {
        i18n::t(match self {
            Tab::Play => "tab.play",
            Tab::Together => "tab.together",
            Tab::Saves => "tab.saves",
            Tab::Setup => "tab.setup",
            Tab::Settings => "tab.settings",
        })
    }
}

/// One page. It lives as long as the window, so it can keep what it read; it reads disks only through `jobs::Loader` or a job.
pub trait Page {
    /// Draws into a column that scrolls. Every control comes from `widgets`, or the pad cannot see it.
    fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx);

    /// The player came to this page: read again what may have changed.
    fn opened(&mut self, _cx: &mut Cx) {}

    /// B or Escape. True: the page went one step back itself (closed a question, left a list). False: the window goes to the page before.
    fn back(&mut self, _cx: &mut Cx) -> bool {
        false
    }

    /// A job ended, whichever page started it; `title` is the key it was started with. The window has already said how it ended.
    fn job_ended(&mut self, _cx: &mut Cx, _title: &'static str, _outcome: &Outcome) {}

    /// The game ended; the job after it has just begun.
    fn game_ended(&mut self, _cx: &mut Cx, _exit: &Exit) {}
}

pub const SMALLEST: egui::Vec2 = egui::vec2(860.0, 540.0);
const FIRST: egui::Vec2 = egui::vec2(1180.0, 760.0);
/// What a title bar and a taskbar take of the screen's height.
const BARS: f32 = 90.0;

/// The window until the player closes it; returns the exit code. `trouble`: the settings file did not read. `profile`: to choose first.
pub fn open(cfg: Config, trouble: Option<Error>, profile: Option<String>) -> i32 {
    crate::care::update::finish_interrupted();
    let size = cfg.window.map_or(FIRST, |w| egui::vec2(w.width, w.height));
    let size = if size.x.is_finite() && size.y.is_finite() { size.max(SMALLEST) } else { FIRST };
    let icon = icons::of_window(cfg.icon);
    let viewport = egui::ViewportBuilder::default()
        .with_title("PKPal")
        .with_app_id(paths::APP_ID)
        .with_icon(icon)
        .with_min_inner_size(SMALLEST)
        .with_inner_size(size)
        .with_maximized(cfg.window.is_some_and(|w| w.maximized))
        .with_fullscreen(platform::game_mode());
    let options = eframe::NativeOptions { viewport, centered: true, ..Default::default() };
    let start = move |cc: &eframe::CreationContext| -> Result<Box<dyn eframe::App>, Box<dyn std::error::Error + Send + Sync>> {
        let mut app = App::new(&cc.egui_ctx, cfg, paths::config_file());
        app.listen_to_pads();
        app.begin(trouble, profile);
        Ok(Box::new(app))
    };
    match eframe::run_native("PKPal", options, Box::new(start)) {
        Ok(()) => 0,
        Err(e) => {
            let e = Error::new("error.no_window").detail(e);
            log::line("window", &e.log_line());
            eprintln!("{}", e.text());
            1
        }
    }
}
