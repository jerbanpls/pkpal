// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Every control of every page, and of every question that takes a page's place, can be reached with the pad's four directions
//! alone (the tabs also with L1 and R1). The pages are filled with made-up answers of the parts they call.

use super::*;
use crate::build::checks::{Check, Level, Report};
use crate::build::setup::Stage;
use crate::build::shaders::Spare;
use crate::care::{steam, update::Release};
use crate::config::Config;
use crate::files::scan::{GameFiles, Kind as FileKind};
use crate::jobs::Loader;
use crate::net::addresses::{Address, Addresses};
use crate::net::cloud::Server;
use crate::net::linkplay::LinkPlay;
use crate::net::relay::Relay;
use crate::players::backup::{Copy, Kind, Plan};
use crate::players::import::Found;
use crate::players::list::{Players, Profile};
use crate::ui::keyboard::{Entry, Keys};
use crate::ui::picker::Picker;
use crate::ui::play::{Data as PlayData, PlayPage};
use crate::ui::saves::{Data as SavesData, SavesPage, Tag as SavesTag};
use crate::ui::settings::{SettingsPage, Tag as SettingsTag, Values};
use crate::ui::setup::{SetupPage, State, Tag as SetupTag};
use crate::ui::together::{Data as TogetherData, Tag as TogetherTag, TogetherPage};
use std::collections::HashSet;

fn ready<T: Clone + Send + 'static>(value: T) -> Loader<T> {
    let loader = Loader::start(|| (), move || value);
    while loader.get().is_none() {
        std::thread::sleep(Duration::from_millis(1));
    }
    loader
}

fn players() -> Players {
    let profile = |id: &str, name: &str| Profile { id: id.into(), name: name.into(), uid: String::new(), nickname: name.into(), net_uid: String::new() };
    Players { active: "default".into(), profiles: vec![profile("default", "Ash"), profile("b", "Misty"), profile("c", "Brock")] }
}

fn play(stage: Stage) -> Box<PlayPage> {
    Box::new(PlayPage { data: Some(ready(PlayData { stage: Ok(stage), players: Ok(players()) })), crashed: true, starting: None, ..PlayPage::default() })
}

fn together() -> Box<TogetherPage> {
    let address = |ip: &str, via: &str| Address { ip: ip.parse().unwrap(), via: via.into() };
    let data = TogetherData {
        link: Ok(LinkPlay::Internet { relay: "192.0.2.10:47610".into(), password: "secret".into() }),
        interact: Ok(None),
        addresses: Ok(Addresses {
            home: vec![address("192.0.2.5", "Wi-Fi"), address("198.51.100.5", "Ethernet")],
            overlay: vec![address("100.64.0.1", "Tailscale")],
            warning: Some(crate::i18n::t("net.public_network").into()),
        }),
        server: Ok(Server { address: "192.0.2.20".into(), storage_port: None, certificate: Some("/tmp/ca.der".into()) }),
    };
    let mut page = Box::<TogetherPage>::default();
    (page.data, page.show_cloud) = (Some(ready(data)), true);
    page
}

fn saves() -> Box<SavesPage> {
    saves_of(players())
}

fn saves_of(players: Players) -> Box<SavesPage> {
    let copy = |n: u64, kind| Copy { name: n.to_string(), kind, at: 1_790_000_000 + n * 3600, player: "Ash".into(), bytes: 2_500_000 };
    let data = SavesData {
        players: Ok(players),
        copies: Ok((0..9).map(|n| copy(n, [Kind::Timed, Kind::AfterPlay, Kind::ByHand, Kind::Before][n as usize % 4])).collect()),
        plan: Ok(Plan { every: 0, after_play: true, keep: 10 }),
        sources: Ok(vec![Found { program: "Eden".into(), path: "/home/player/eden".into() }, Found { program: "Ryujinx".into(), path: "/home/player/ryujinx".into() }]),
    };
    let mut page = Box::<SavesPage>::default();
    page.data = Some(ready(data));
    page
}

fn setup(blocked: bool) -> Box<SetupPage> {
    let check = |level, title: &str, advice: &str| Check { level, title: title.into(), advice: advice.into() };
    let mut checks = vec![check(Level::Fine, "Vulkan", ""), check(Level::Warning, "Memory", "Use fewer cores.")];
    if blocked {
        checks.push(check(Level::Blocked, "Disk space", "Free some space."));
    }
    let state = State {
        stage: Ok(Stage::Fresh),
        candidates: vec!["/home/player/Downloads/game.nup".into()],
        spare: Ok(Spare { loose_bytes: 19_000_000_000, leftover_bytes: 5_000_000_000 }),
        earlier: Some("/home/player/launcher.json".into()),
    };
    let files = GameFiles { path: "/home/player/game.nup".into(), kind: FileKind::Nup, version: "3.0.0".into(), bytes: 8_000_000_000, add_ons: vec![] };
    Box::new(SetupPage {
        state: Some(ready(state)),
        checks: Some(ready(Ok(Report { checks, needed_bytes: 40_000_000_000, suggest_gentle: true }))),
        chosen: Some((files.path.clone(), ready(Ok(files)))),
        ..Default::default()
    })
}

fn settings() -> Box<SettingsPage> {
    // every extra on, so that the settings below each switch are there too
    let on = crate::players::extras::all().iter().filter(|e| e.range.is_none()).map(|e| (("pkp", e.key), "1".to_string()));
    let mut page = Box::new(SettingsPage { values: Some(ready(Ok(on.collect::<Values>()))), ..Default::default() });
    page.help.data = Some(ready(crate::ui::help::Data { steam: Ok(steam::Status::Present), menu: Ok(Some(false)) }));
    let release = Release { version: "9.0.0".into(), page: String::new(), file: String::new(), url: String::new(), bytes: 0, sha256: String::new() };
    page.help.release = Some(ready(Ok(Some(release))));
    page
}

struct Bench {
    ctx: egui::Context,
    app: App,
    size: egui::Vec2,
    /// What the bars leave of the window.
    page: egui::Rect,
}

impl Bench {
    fn new(tab: Tab, page: Box<dyn Page>, size: egui::Vec2) -> Bench {
        let ctx = egui::Context::default();
        let app = App::new(&ctx, Config::default(), None);
        let mut b = Bench { ctx, app, size, page: egui::Rect::NOTHING };
        b.app.tab = tab;
        b.app.pages[tab as usize] = page;
        b.app.cx.input = Input::Pad;
        for _ in 0..4 {
            b.frame(Vec::new());
        }
        b
    }

    fn frame(&mut self, events: Vec<Event>) {
        let screen_rect = Some(egui::Rect::from_min_size(egui::Pos2::ZERO, self.size));
        let mut raw = egui::RawInput { events, screen_rect, focused: true, ..Default::default() };
        self.app.input(&self.ctx, &mut raw);
        let app = &mut self.app;
        let page = &mut self.page;
        let _ = self.ctx.run(raw, |ctx| {
            app.draw(ctx);
            *page = ctx.available_rect();
        });
    }

    fn focused(&self) -> Option<Id> {
        self.ctx.memory(|m| m.focused())
    }

    fn press(&mut self, from: Id, action: Action) -> Option<Id> {
        self.ctx.memory_mut(|m| m.request_focus(from));
        self.frame(Vec::new());
        let mut events = Vec::new();
        self.app.act(action, &mut events);
        self.frame(events);
        self.frame(Vec::new());
        self.focused()
    }

    /// What can be used in the last picture, but for the tabs.
    fn controls(&self) -> Vec<(Id, egui::Rect)> {
        let tabs: Vec<Id> = Tab::ALL.iter().map(|t| tab_id(*t)).collect();
        self.ctx.viewport(|v| {
            let all = v.prev_pass.widgets.layers().flat_map(|(_, w)| w.iter());
            // what drags is a scroll area or its bar, not a control
            all.filter(|w| w.enabled && w.sense.senses_click() && !w.sense.senses_drag() && !tabs.contains(&w.id)).map(|w| (w.id, w.rect)).collect()
        })
    }

    /// Fails with the controls the pad cannot get to; returns how many there are.
    fn all_reached(&mut self, what: &str) -> usize {
        let start = self.focused().unwrap_or_else(|| panic!("{what}: nothing has the focus"));
        let (mut seen, mut queue) = (HashSet::from([start]), vec![start]);
        while let Some(from) = queue.pop() {
            for action in [Action::Up, Action::Down, Action::Left, Action::Right, Action::Bars] {
                if let Some(to) = self.press(from, action) {
                    if seen.insert(to) {
                        queue.push(to);
                    }
                }
            }
        }
        let controls = self.controls();
        eprintln!("{what}: reached {:?}", controls.iter().filter(|(id, _)| seen.contains(id)).map(|(_, r)| (r.left() as i32, r.top() as i32)).collect::<Vec<_>>());
        let missed: Vec<egui::Rect> = controls.iter().filter(|(id, _)| !seen.contains(id)).map(|(_, rect)| *rect).collect();
        assert!(missed.is_empty(), "{what} at {:?}: not reached: {missed:?}", self.size);
        controls.len()
    }
}

const SIZES: [egui::Vec2; 2] = [egui::vec2(860.0, 540.0), egui::vec2(1280.0, 800.0)];

#[test]
fn every_control_of_every_page_is_reached_by_the_pad() {
    for language in ["en", "de", "ja"] {
        crate::i18n::set_in_this_test(language);
        for size in SIZES {
            let pages: [(Tab, Box<dyn Page>, usize); 8] = [
                (Tab::Play, play(Stage::Ready), 4),
                (Tab::Play, play(Stage::Playable), 4),
                (Tab::Play, play(Stage::Update { long: true }), 4),
                (Tab::Together, together(), 14),
                (Tab::Saves, saves(), 25),
                (Tab::Setup, setup(false), 8),
                (Tab::Setup, setup(true), 7),
                (Tab::Settings, settings(), 80),
            ];
            for (tab, page, at_least) in pages {
                let count = Bench::new(tab, page, size).all_reached(&format!("{language} {tab:?}"));
                assert!(count >= at_least, "{language} {tab:?}: only {count} controls");
            }
        }
    }
}

#[test]
fn every_control_of_the_questions_is_reached_by_the_pad() {
    let folder = crate::fsutil::TestDir::new("reach");
    for name in ["one", "two"] {
        std::fs::create_dir(folder.join(name)).unwrap();
        std::fs::write(folder.join(format!("{name}.nup")), "").unwrap();
    }
    let here = || Some(folder.join(""));
    for size in SIZES {
        let mut pages: Vec<(&str, Tab, Box<dyn Page>)> = Vec::new();
        let mut page = setup(false);
        page.overlay.pick(SetupTag::File, Picker::file("Choose", &["nup"], here()));
        pages.push(("files", Tab::Setup, page));
        let mut page = setup(false);
        page.overlay.pick(SetupTag::GameFolder, Picker::folder("Choose", here()));
        pages.push(("folders", Tab::Setup, page));
        for (what, keys) in [("text", Keys::Text), ("address", Keys::Address), ("number", Keys::Number)] {
            let mut page = together();
            page.overlay.write(TogetherTag::Address, Entry::new("Type", "1", keys, 20));
            pages.push((what, Tab::Together, page));
        }
        let mut page = saves();
        page.overlay.sure(SavesTag::Export, "Sure?".into(), "Yes");
        pages.push(("question", Tab::Saves, page));
        let mut page = settings();
        page.overlay.pick(SettingsTag::SaveFolder, Picker::folder("Choose", here()));
        pages.push(("save folder", Tab::Settings, page));
        for (what, tab, page) in pages {
            let mut b = Bench::new(tab, page, size);
            // the picker reads its folder in the background
            std::thread::sleep(Duration::from_millis(100));
            b.frame(Vec::new());
            b.frame(Vec::new());
            assert!(b.all_reached(what) >= 2, "{what}");
        }
    }
}

/// The first player's save cannot be removed, so nothing offers it, whoever plays.
/// What a page reads comes in above the control that had the focus.
#[test]
fn a_page_opened_with_the_pad_starts_at_its_top_also_when_its_settings_come_late() {
    let mut late = settings();
    let values = late.values.take();
    let mut b = Bench::new(Tab::Settings, Box::new(SettingsPage::default()), egui::vec2(1180.0, 760.0));
    let before = b.focused();
    late.values = values;
    b.app.pages[Tab::Settings as usize] = late;
    for _ in 0..4 {
        b.frame(Vec::new());
    }
    let top = b.controls().into_iter().min_by(|a, b| (a.1.top(), a.1.left()).partial_cmp(&(b.1.top(), b.1.left())).unwrap()).unwrap();
    assert_ne!(before, b.focused());
    assert_eq!(b.focused(), Some(top.0));
    assert!(b.page.contains_rect(top.1), "{:?} in {:?}", top.1, b.page);
    // once the player has moved on, nothing takes the focus away
    b.press(top.0, Action::Down);
    let moved = b.focused();
    b.frame(Vec::new());
    assert_ne!(moved, Some(top.0));
    assert_eq!(b.focused(), moved);
}

#[test]
fn remove_is_offered_only_where_it_is_done() {
    for size in SIZES {
        let first = Bench::new(Tab::Saves, saves(), size).controls().len();
        let mut b = Bench::new(Tab::Saves, saves_of(Players { active: "b".into(), ..players() }), size);
        // the first player gains "Use", the second loses "Use" and "Remove"
        assert_eq!(b.controls().len(), first - 1);
        assert_eq!(b.all_reached("the second player plays"), first - 1);
    }
}

/// Whoever types with the pad sees every key at once, in the smallest window and in every language.
#[test]
fn the_keys_on_the_screen_fit_without_scrolling() {
    for language in crate::i18n::LANGUAGES {
        crate::i18n::set_in_this_test(language.code);
        for keys in [Keys::Text, Keys::Address, Keys::Number] {
            let mut page = together();
            // the longest text there is, of the widest letters
            page.overlay.write(TogetherTag::Address, Entry::new(crate::i18n::t("together.password"), "W".repeat(64), keys, 64));
            let b = Bench::new(Tab::Together, page, SIZES[0]);
            let hidden: Vec<egui::Rect> = b.controls().into_iter().map(|(_, rect)| rect).filter(|r| !b.page.contains_rect(*r)).collect();
            assert!(hidden.is_empty(), "{keys:?} in {}: outside {:?}: {hidden:?}", language.code, b.page);
        }
    }
}

#[test]
fn the_job_card_and_a_message_are_reached_and_b_closes_a_question() {
    let mut b = Bench::new(Tab::Saves, saves(), SIZES[0]);
    let (_go, wait) = std::sync::mpsc::channel::<()>();
    b.app.cx.start_job("tab.saves", move |_| {
        let _ = wait.recv();
        Ok(String::new())
    });
    b.app.cx.say("message");
    for _ in 0..3 {
        b.frame(Vec::new());
    }
    b.all_reached("job and message");
    let mut page = together();
    page.overlay.write(TogetherTag::RelayPort, Entry::new("Port", "1", Keys::Number, 5));
    let mut b = Bench::new(Tab::Together, page, SIZES[0]);
    let keys = b.controls().len();
    let at = b.focused().unwrap();
    b.press(at, Action::Back);
    b.frame(Vec::new());
    assert_eq!(b.app.tab, Tab::Together);
    assert_ne!(b.controls().len(), keys, "the keys are gone and the page is back");
    assert!(b.focused().is_some());
}

#[test]
fn a_running_relay_can_be_stopped_by_the_pad() {
    let mut page = together();
    page.relay = Relay::start(0, "").ok();
    assert!(page.relay.is_some());
    Bench::new(Tab::Together, page, SIZES[0]).all_reached("relay running");
}

/// The owner's rule: every extra of the game has its switch in Settings > Gameplay, off until the player wants it. What the runtime
/// publishes is read here by itself, and the page is drawn: an extra without a control or a name of its own fails.
#[test]
fn every_extra_has_its_row_in_settings() {
    const SCHEMA: &str = include_str!("../../../../runtime/docs/pkp_ini_schema.json");
    let schema: serde_json::Value = serde_json::from_str(SCHEMA).unwrap();
    let section = schema["sections"].as_array().unwrap().iter().find(|s| s["name"] == "pkp").unwrap();
    let extras: Vec<_> = section["keys"].as_array().unwrap().iter().filter(|k| k["group"] == "gameplay" && k["hidden"] != true).collect();
    assert!(!extras.is_empty());
    crate::i18n::set_in_this_test("en");
    // tall enough that nothing is scrolled out of the picture
    let mut b = Bench::new(Tab::Settings, settings(), egui::vec2(860.0, 12_000.0));
    let shapes = {
        let screen_rect = Some(egui::Rect::from_min_size(egui::Pos2::ZERO, b.size));
        let app = &mut b.app;
        b.ctx.run(egui::RawInput { screen_rect, ..Default::default() }, |ctx| app.draw(ctx)).shapes
    };
    let drawn: Vec<String> = shapes.iter().filter_map(|s| if let egui::Shape::Text(t) = &s.shape { Some(t.galley.text().to_string()) } else { None }).collect();
    for k in extras {
        let key = k["key"].as_str().unwrap();
        assert!(k["type"] == "bool" || k["min"].is_i64() && k["max"].is_i64(), "{key}: the page has no control for a {}", k["type"]);
        let text: &'static str = format!("settings.extra_{key}").leak();
        let name = crate::i18n::english(text);
        assert_ne!(name, text, "{key}: no name in en.json ({text})");
        assert!(drawn.iter().any(|d| d == name), "{key}: \"{name}\" is not on the Settings page");
        for language in crate::i18n::LANGUAGES {
            crate::i18n::set_in_this_test(language.code);
            assert!(language.code == "en" || crate::i18n::t(text) != name || name == "Cheats", "{key}: not translated into {}", language.code);
        }
        crate::i18n::set_in_this_test("en");
    }
}

#[test]
fn the_pad_chooses_another_icon_and_the_window_gets_it_once() {
    use crate::config::Icon;
    crate::i18n::set_in_this_test("en");
    let mut b = Bench::new(Tab::Settings, settings(), egui::vec2(860.0, 12_000.0));
    assert!(b.all_reached("settings") >= 83);
    let draw = |b: &mut Bench| {
        let raw = egui::RawInput { screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, b.size)), focused: true, ..Default::default() };
        let app = &mut b.app;
        b.ctx.run(raw, |ctx| app.draw(ctx))
    };
    let icons = |out: &egui::FullOutput| out.viewport_output[&egui::ViewportId::ROOT].commands.iter().filter(|c| matches!(c, egui::ViewportCommand::Icon(Some(_)))).count();
    let before = draw(&mut b);
    assert_eq!((b.app.cx.cfg.icon, icons(&before)), (Icon::Leaf, 0));
    let name = before.shapes.iter().find_map(|s| match &s.shape {
        egui::Shape::Text(t) if t.galley.text() == "Bouquet" => Some(t.pos),
        _ => None,
    });
    let button = b.controls().into_iter().find(|(_, rect)| rect.contains(name.unwrap())).unwrap().0;
    b.ctx.memory_mut(|m| m.request_focus(button));
    draw(&mut b);
    let mut events = Vec::new();
    b.app.act(Action::Press, &mut events);
    let app = &mut b.app;
    let screen_rect = Some(egui::Rect::from_min_size(egui::Pos2::ZERO, b.size));
    let pressed = b.ctx.run(egui::RawInput { events, screen_rect, focused: true, ..Default::default() }, |ctx| app.draw(ctx));
    assert_eq!(b.app.cx.cfg.icon, Icon::Bouquet);
    let after = draw(&mut b);
    assert_eq!(icons(&pressed) + icons(&after), 1);
    assert_eq!(icons(&draw(&mut b)), 0);
}
