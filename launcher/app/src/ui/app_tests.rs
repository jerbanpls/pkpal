// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The frame of the window, played without a window.

use super::*;
use crate::config;
use crate::fsutil::TestDir;
use crate::jobs::Outcome;

struct Bench {
    ctx: egui::Context,
    app: App,
    size: egui::Vec2,
}

impl Bench {
    fn new(settings: Option<PathBuf>) -> Bench {
        let ctx = egui::Context::default();
        let app = App::new(&ctx, Config::default(), settings);
        let mut bench = Bench { ctx, app, size: egui::vec2(1000.0, 700.0) };
        bench.frame(Vec::new());
        bench
    }

    fn frame(&mut self, events: Vec<Event>) {
        let screen_rect = Some(egui::Rect::from_min_size(egui::Pos2::ZERO, self.size));
        let mut raw = egui::RawInput { events, screen_rect, focused: true, ..Default::default() };
        self.app.input(&self.ctx, &mut raw);
        let app = &mut self.app;
        let _ = self.ctx.run(raw, |ctx| app.draw(ctx));
    }

    /// One press, and the picture after it, as the window draws them.
    fn pad(&mut self, action: Action) {
        let mut events = Vec::new();
        self.app.act(action, &mut events);
        self.frame(events);
        self.frame(Vec::new());
        assert!(self.ctx.memory(|m| m.focused().is_some()), "{action:?}: nothing has the focus");
    }
}

#[test]
fn a_pad_reaches_every_page_and_comes_back() {
    let mut b = Bench::new(None);
    for tab in &Tab::ALL[1..] {
        b.pad(Action::NextTab);
        assert_eq!(b.app.tab, *tab);
    }
    b.pad(Action::NextTab); // the end is the end
    assert_eq!(b.app.tab, Tab::Settings);
    for tab in Tab::ALL[..4].iter().rev() {
        b.pad(Action::Back);
        assert_eq!(b.app.tab, *tab);
    }
    b.pad(Action::Back); // nothing before the first page: stays
    assert_eq!(b.app.tab, Tab::Play);
}

#[test]
fn the_mouse_and_the_pad_each_get_their_size() {
    let mut b = Bench::new(None);
    let body = |b: &Bench| b.ctx.style().text_styles[&egui::TextStyle::Body].size;
    let small = body(&b);
    b.pad(Action::Down);
    assert!(body(&b) > small);
    b.frame(vec![Event::PointerMoved(egui::pos2(100.0, 100.0))]);
    b.frame(vec![Event::PointerMoved(egui::pos2(101.0, 100.0))]);
    assert!(body(&b) > small, "a touch of the table is no use of the mouse");
    b.frame(vec![Event::PointerMoved(egui::pos2(200.0, 100.0))]);
    assert_eq!(body(&b), small);
}

#[test]
fn every_language_shows_all_tabs_in_the_smallest_window() {
    for language in crate::i18n::LANGUAGES {
        crate::i18n::set_in_this_test(language.code);
        let mut b = Bench::new(None);
        b.size = super::super::SMALLEST;
        b.pad(Action::Down); // the larger sizes, and L1 and R1 beside the tabs
        b.frame(Vec::new());
        let last = b.ctx.read_response(tab_id(Tab::Settings)).unwrap().rect;
        assert!(last.right() + KEY_WIDTH <= b.size.x, "{}: {last:?}", language.code);
    }
}

#[test]
fn a_click_on_a_tab_opens_it() {
    let mut b = Bench::new(None);
    b.frame(Vec::new());
    let at = b.ctx.read_response(tab_id(Tab::Saves)).unwrap().rect.center();
    b.frame(vec![Event::PointerMoved(at)]);
    for pressed in [true, false] {
        b.frame(vec![Event::PointerButton { pos: at, button: egui::PointerButton::Primary, pressed, modifiers: Default::default() }]);
    }
    assert_eq!(b.app.tab, Tab::Saves);
}

#[test]
fn a_window_taller_than_the_screen_is_made_lower_once() {
    let mut b = Bench::new(None);
    let mut heights = |screen: f32| {
        b.app.fits = false;
        [0; 2].map(|_| {
            let mut raw = egui::RawInput { screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, super::super::FIRST)), ..Default::default() };
            raw.viewports.entry(egui::ViewportId::ROOT).or_default().monitor_size = Some(egui::vec2(1366.0, screen));
            let app = &mut b.app;
            let out = b.ctx.run(raw, |ctx| app.draw(ctx));
            out.viewport_output[&egui::ViewportId::ROOT].commands.iter().find_map(|c| match c {
                egui::ViewportCommand::InnerSize(size) => Some(size.y),
                _ => None,
            })
        })
    };
    assert_eq!(heights(768.0), [Some(768.0 - super::super::BARS), None]);
    assert_eq!(heights(1080.0), [None, None]);
}

/// It opens in the middle of the whole screen, the taskbar included.
#[test]
fn a_window_that_opens_behind_the_taskbar_is_moved_up() {
    let mut b = Bench::new(None);
    let mut moved_to = |height: f32, top: f32, screen: f32| {
        b.app.fits = false;
        let size = egui::vec2(1180.0, height);
        let mut raw = egui::RawInput { screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, size)), ..Default::default() };
        let window = raw.viewports.entry(egui::ViewportId::ROOT).or_default();
        window.monitor_size = Some(egui::vec2(1366.0, screen));
        window.outer_rect = Some(egui::Rect::from_min_size(egui::pos2(93.0, top), size));
        let app = &mut b.app;
        let out = b.ctx.run(raw, |ctx| app.draw(ctx));
        out.viewport_output[&egui::ViewportId::ROOT].commands.iter().find_map(|c| match c {
            egui::ViewportCommand::OuterPosition(to) => Some((to.x, to.y)),
            _ => None,
        })
    };
    assert_eq!(moved_to(678.0, 45.0, 768.0), Some((93.0, 0.0)));
    assert_eq!(moved_to(600.0, 84.0, 768.0), Some((93.0, 78.0)));
    assert_eq!(moved_to(760.0, 4.0, 768.0), Some((93.0, 0.0)));
    assert_eq!(moved_to(760.0, 160.0, 1080.0), None);
    assert_eq!(moved_to(678.0, 900.0, 768.0), None, "on a screen below the first");
}

#[test]
fn the_size_of_the_window_is_kept_when_it_closes() {
    let dir = TestDir::new("window");
    let file = dir.join("launcher.json");
    let mut b = Bench::new(Some(file.clone()));
    b.size = egui::vec2(1234.0, 777.0);
    b.frame(Vec::new());
    b.app.close();
    assert_eq!(config::load(&file).unwrap().window, Some(Window { width: 1234.0, height: 777.0, maximized: false }));
}

#[test]
fn a_switch_keeps_what_a_job_has_written_meanwhile() {
    let dir = TestDir::new("meanwhile");
    let file = dir.join("launcher.json");
    let mut b = Bench::new(Some(file.clone()));
    b.app.cx.change(|cfg| cfg.gentle_build = true);
    let window = b.app.cx.cfg.window;
    config::update(&file, &Config::default(), |cfg| cfg.dump_dir = "new".into()).1.unwrap();
    b.app.cx.change(|cfg| cfg.minimize_on_play = true);
    let wanted = Config { gentle_build: true, minimize_on_play: true, dump_dir: "new".into(), window, ..Config::default() };
    assert_eq!(config::load(&file).unwrap(), wanted);
    assert_eq!(b.app.cx.cfg, wanted);
}

#[test]
fn the_end_of_a_job_keeps_the_window_and_changes_without_a_file() {
    let dir = TestDir::new("job_end");
    let mut b = Bench::new(Some(dir.join("launcher.json")));
    b.app.cx.cfg.gentle_build = true;
    let before = b.app.cx.cfg.clone();
    b.app.cx.read_settings_again();
    assert_eq!(b.app.cx.cfg, before);
}

#[test]
fn one_job_at_a_time_and_its_end_is_told() {
    let mut b = Bench::new(None);
    let (go, wait) = std::sync::mpsc::channel::<()>();
    b.app.cx.start_job("tab.setup", move |_| {
        wait.recv().unwrap();
        Ok("all fine".into())
    });
    b.app.cx.start_job("tab.saves", |_| unreachable!());
    assert_eq!(b.app.cx.notice.as_ref().map(|n| n.bad), Some(true));
    b.frame(Vec::new());
    go.send(()).unwrap();
    let job = b.app.cx.job.as_ref().unwrap().1.clone();
    while !job.finished() {
        std::thread::sleep(Duration::from_millis(5));
    }
    b.frame(Vec::new());
    assert_eq!(job.snapshot().outcome, Some(Outcome::Done("all fine".into())));
    assert!(!b.app.cx.busy());
    assert_eq!(b.app.cx.notice.as_ref().unwrap().text, "all fine");
}

#[test]
fn nothing_starts_by_itself() {
    let mut b = Bench::new(None);
    b.app.begin(None, None);
    b.frame(Vec::new());
    assert!(!b.app.cx.busy() && b.app.cx.game.is_none() && b.app.cx.notice.is_none());
}

#[test]
fn an_idle_window_draws_nothing() {
    for (look, tab) in [(Look::Dark, Tab::Play), (Look::Light, Tab::Play), (Look::Light, Tab::Saves)] {
        let mut b = Bench::new(None);
        b.app.cx.cfg.look = look;
        b.app.open(tab);
        let idle = (0..40).any(|_| {
            std::thread::sleep(Duration::from_millis(20)); // the page reads its data in the background
            let app = &mut b.app;
            let out = b.ctx.run(egui::RawInput { focused: true, ..Default::default() }, |ctx| app.draw(ctx));
            out.viewport_output[&egui::ViewportId::ROOT].repaint_delay == Duration::MAX
        });
        assert!(idle, "{look:?} {tab:?} asks for picture after picture");
    }
}
