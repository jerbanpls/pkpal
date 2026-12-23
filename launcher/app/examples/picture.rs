// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Draws the launcher's window, plays a pad on it and saves a picture. For the people who build it; start it with
//! launcher/scripts/picture.sh, which gives it a screen nobody sees. It reads and writes no settings.
//!
//!   picture OUT.png [WIDTHxHEIGHT] [dark|light] [language] [game=FOLDER] [step ...]
//!   steps: up down left right press back prev next (a pad), mouse (back to the mouse's size), wait (a second)

use eframe::egui::{self, Event, UserData, ViewportCommand};
use pkpal_app::config::{Config, Look};
use pkpal_app::ui::{pad::Action, App};
use std::time::{Duration, Instant};

const SETTLE: Duration = Duration::from_millis(250);

enum Step {
    Pad(Action),
    Mouse,
    Wait,
}

struct Player {
    app: App,
    steps: std::vec::IntoIter<Step>,
    next: Instant,
    asked: bool,
    out: String,
}

impl eframe::App for Player {
    fn raw_input_hook(&mut self, ctx: &egui::Context, raw: &mut egui::RawInput) {
        if self.next <= Instant::now() {
            self.next = Instant::now() + SETTLE;
            match self.steps.next() {
                Some(Step::Pad(action)) => self.app.act(action, &mut raw.events),
                Some(Step::Mouse) => raw.events.push(Event::PointerButton {
                    pos: egui::pos2(1.0, 1.0),
                    button: egui::PointerButton::Primary,
                    pressed: false,
                    modifiers: egui::Modifiers::NONE,
                }),
                Some(Step::Wait) => self.next += Duration::from_secs(1),
                None if !self.asked => {
                    self.asked = true;
                    ctx.send_viewport_cmd(ViewportCommand::Screenshot(UserData::default()));
                }
                None => (),
            }
        }
        raw.focused = true; // no window manager on that screen gives it the focus, and without it nothing shows where the pad is
        self.app.raw_input_hook(ctx, raw);
    }

    fn update(&mut self, ctx: &egui::Context, frame: &mut eframe::Frame) {
        self.app.update(ctx, frame);
        let picture = ctx.input(|i| i.events.iter().find_map(|e| if let Event::Screenshot { image, .. } = e { Some(image.clone()) } else { None }));
        if let Some(picture) = picture {
            let [width, height] = picture.size;
            image::save_buffer(&self.out, picture.as_raw(), width as u32, height as u32, image::ColorType::Rgba8).expect("the picture is written");
            std::process::exit(0);
        }
        ctx.request_repaint();
    }
}

fn main() {
    let mut args = std::env::args().skip(1);
    let out = args.next().expect("picture OUT.png [WIDTHxHEIGHT] [dark|light] [language] [game=FOLDER] [step ...]");
    let no_game = std::env::temp_dir().join("pkpal-picture-no-game").to_string_lossy().into_owned();
    let mut cfg = Config { look: Look::Dark, language: "en".into(), game_dir: no_game, ..Config::default() };
    let (mut size, mut steps) = (egui::vec2(1180.0, 760.0), vec![Step::Wait]);
    for arg in args {
        let step = match arg.as_str() {
            "dark" => { cfg.look = Look::Dark; continue }
            "light" => { cfg.look = Look::Light; continue }
            "up" => Action::Up,
            "down" => Action::Down,
            "left" => Action::Left,
            "right" => Action::Right,
            "press" => Action::Press,
            "back" => Action::Back,
            "prev" => Action::PreviousTab,
            "next" => Action::NextTab,
            "mouse" => { steps.push(Step::Mouse); continue }
            "wait" => { steps.push(Step::Wait); continue }
            other => {
                if let Some(folder) = other.strip_prefix("game=") {
                    cfg.game_dir = folder.into();
                } else if let Some((w, h)) = other.split_once('x').and_then(|(w, h)| Some((w.parse().ok()?, h.parse().ok()?))) {
                    size = egui::vec2(w, h);
                } else if pkpal_app::i18n::LANGUAGES.iter().any(|l| l.code == other) {
                    cfg.language = other.into();
                } else {
                    panic!("no such step or setting: {other}");
                }
                continue;
            }
        };
        steps.push(Step::Pad(step));
    }
    pkpal_app::i18n::set(&cfg.language);
    let viewport = egui::ViewportBuilder::default().with_inner_size(size).with_position([0.0, 0.0]);
    let options = eframe::NativeOptions { viewport, ..Default::default() };
    let start = move |cc: &eframe::CreationContext| -> Result<Box<dyn eframe::App>, Box<dyn std::error::Error + Send + Sync>> {
        let mut app = App::new(&cc.egui_ctx, cfg, None);
        app.begin(None, None);
        Ok(Box::new(Player { app, steps: steps.into_iter(), next: Instant::now(), asked: false, out }))
    };
    eframe::run_native("PKPal picture", options, Box::new(start)).expect("a window");
}
