// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The frame around the pages: the tabs, the job's card, messages, the pad's hints; who has the focus; the end of jobs and of the game.

use super::pad::{Action, Pad};
use super::widgets::{self, PadButton};
use super::focus::Focus;
use super::garden::Garden;
use super::{icons, look, rest::Rest, Cx, Input, Page, Tab};
use crate::config::{Config, Look, Window};
use crate::care::update::{self, Release};
use crate::jobs::{Job, Loader, Stop};
use crate::{i18n::{t, tf}, log, paths, platform, play, players, Error, Result};
use eframe::egui::{self, scroll_area::ScrollBarVisibility, Align, CentralPanel, Color32, Event, Frame, Id, Key, Layout, Margin, RichText, Sense, Stroke, TopBottomPanel};
use std::path::PathBuf;
use std::time::{Duration, Instant};

const PAGE_WIDTH: f32 = 920.0;
/// The pointer moved on purpose, not by a touch of the table.
const MOVED: f32 = 6.0;
/// Room for `R1` after the last tab.
const KEY_WIDTH: f32 = 44.0;
/// How long a closed window waits for its job to stop.
const LAST_CALL: Duration = Duration::from_secs(5);

pub struct App {
    cx: Cx,
    pages: [Box<dyn Page>; 5],
    tab: Tab,
    /// The window was looked at once: does it fit the screen.
    fits: bool,
    /// The pages before this one, for B.
    before: Vec<Tab>,
    pad: Option<Pad>,
    garden: Garden,
    /// What the style was made for.
    styled: Option<(Look, Input)>,
    focus: Focus,
    back: bool,
    pointer: Option<egui::Pos2>,
    /// Steam's Game Mode: always drawn for a pad, though its touchpad is a mouse.
    game_mode: bool,
    /// The look for a new version at the start, when the player switched it on.
    newer: Option<Loader<Result<Option<Release>>>>,
    rest: Rest,
}

impl App {
    /// `settings_file`: where changes go; None: nowhere.
    pub fn new(ctx: &egui::Context, cfg: Config, settings_file: Option<PathBuf>) -> App {
        look::install_fonts(ctx);
        let game_mode = platform::game_mode();
        App {
            cx: Cx::new(ctx, cfg, settings_file, if game_mode { Input::Pad } else { Input::Mouse }),
            pages: [
                Box::<super::play::PlayPage>::default(),
                Box::<super::together::TogetherPage>::default(),
                Box::<super::saves::SavesPage>::default(),
                Box::<super::setup::SetupPage>::default(),
                Box::<super::settings::SettingsPage>::default(),
            ],
            tab: Tab::Play,
            fits: false,
            before: Vec::new(),
            pad: None,
            garden: Garden::default(),
            styled: None,
            focus: Focus { again: true, ..Focus::default() },
            back: false,
            pointer: None,
            game_mode,
            newer: None,
            rest: Rest::default(),
        }
    }

    pub fn listen_to_pads(&mut self) {
        self.pad = Some(Pad::start(&self.cx.ctx));
    }

    /// What the start of the program brought along.
    pub fn begin(&mut self, trouble: Option<Error>, profile: Option<String>) {
        if let Some(name) = profile {
            let chosen = players::list::select(&self.cx.game_dir, &name);
            self.cx.ok(chosen);
        }
        if let Some(e) = trouble {
            self.cx.fail(&e);
        }
        if self.cx.cfg.update_check && !paths::managed() {
            self.newer = Some(Loader::start(self.cx.wake(), update::check));
        }
        self.rest.look(&self.cx);
        let (page, cx) = self.page();
        page.opened(cx);
    }

    fn page(&mut self) -> (&mut Box<dyn Page>, &mut Cx) {
        (&mut self.pages[self.tab as usize], &mut self.cx)
    }

    pub fn open(&mut self, tab: Tab) {
        if tab != self.tab {
            self.before.push(self.tab);
            self.show_tab(tab);
        }
    }

    fn show_tab(&mut self, tab: Tab) {
        self.tab = tab;
        self.focus.again = true;
        self.focus.to_top = true;
        let (page, cx) = self.page();
        page.opened(cx);
        cx.ctx.request_repaint();
    }

    fn step_back(&mut self) {
        let (page, cx) = self.page();
        if !page.back(cx) {
            if let Some(tab) = self.before.pop() {
                self.show_tab(tab);
            }
        }
    }

    /// What a pad did, turned into keys where egui has them. Public for examples/picture.rs, which plays a pad.
    pub fn act(&mut self, action: Action, events: &mut Vec<Event>) {
        self.cx.input = Input::Pad;
        let place = Tab::ALL.iter().position(|t| *t == self.tab).unwrap_or(0);
        let key = match action {
            Action::Up => Key::ArrowUp,
            Action::Down => Key::ArrowDown,
            Action::Left => Key::ArrowLeft,
            Action::Right => Key::ArrowRight,
            Action::Press => Key::Enter,
            Action::Back => Key::Escape,
            Action::Bars => return self.focus.step_to_bars(&self.cx.ctx),
            Action::PreviousTab => return self.open(Tab::ALL[place.saturating_sub(1)]),
            Action::NextTab => return self.open(Tab::ALL[(place + 1).min(Tab::ALL.len() - 1)]),
        };
        for pressed in [true, false] {
            events.push(Event::Key { key, physical_key: None, pressed, repeat: false, modifiers: egui::Modifiers::NONE });
        }
    }

    fn see_mouse(&mut self, events: &[Event]) {
        for event in events {
            let used = match event {
                Event::PointerButton { .. } | Event::MouseWheel { .. } => true,
                Event::PointerMoved(to) => {
                    let from = *self.pointer.get_or_insert(*to);
                    from.distance(*to) > MOVED
                }
                _ => false,
            };
            if used && !self.game_mode {
                self.cx.input = Input::Mouse;
                self.pointer = None;
            }
        }
    }

    fn told_of_a_newer_version(&mut self) {
        let Some(found) = self.newer.as_ref().and_then(Loader::get) else { return };
        self.newer = None;
        match found {
            Ok(Some(release)) => self.cx.say(tf("help.new_version", &[("version", &release.version)])),
            Ok(None) => (),
            Err(e) => log::line("update", &e.log_line()), // nobody asked: the player is not bothered
        }
    }

    fn ends(&mut self) {
        if let Some((title, outcome)) = self.cx.take_ended() {
            self.cx.read_settings_again();
            self.cx.tell_outcome(&outcome);
            self.pages.iter_mut().for_each(|page| page.job_ended(&mut self.cx, title, &outcome));
            self.rest.job_ended(&self.cx, title, &outcome);
        }
        // the job after the game has to wait for one that runs
        if self.cx.busy() {
            return;
        }
        if let Some(exit) = self.cx.game.as_ref().and_then(|game| game.exit()) {
            self.cx.game = None;
            let (game_dir, theirs) = (self.cx.game_dir.clone(), exit.clone());
            self.cx.start_job("play.after", move |job| play::start::after(job, &game_dir, &theirs));
            if !exit.well() {
                // the Play page says it: a message up here would go with the end of the job above
                log::line("window", &Error::new("play.crashed").detail(format!("exit code {:?}, {} reports", exit.code, exit.reports.len())).log_line());
            }
            self.pages.iter_mut().for_each(|page| page.game_ended(&mut self.cx, &exit));
        }
        self.rest.begin(&mut self.cx);
    }

    fn header(&mut self, ctx: &egui::Context) {
        let p = look::palette(ctx);
        let pad = self.cx.input == Input::Pad;
        let frame = Frame::new().fill(p.surface).inner_margin(Margin::symmetric(18, if pad { 12 } else { 8 }));
        let mark = self.cx.icons.picture(ctx, self.cx.cfg.icon);
        let mut chosen = None;
        TopBottomPanel::top("tabs").frame(frame).show(ctx, |ui| {
            ui.horizontal(|ui| {
                let size = if pad { 38.0 } else { 30.0 };
                ui.image((mark.id(), egui::Vec2::splat(size)));
                ui.label(RichText::new("PKPal").font(look::wordmark(size * 0.8)).color(p.ink));
                ui.add_space(size * 0.5);
                ui.spacing_mut().item_spacing.x = 4.0;
                if pad {
                    widgets::pad_key(ui, "L1");
                }
                let side = tab_side(ui, if pad { KEY_WIDTH } else { 0.0 });
                for tab in Tab::ALL {
                    if tab_button(ui, tab, tab == self.tab, side).clicked() {
                        chosen = Some(tab);
                    }
                }
                if pad {
                    widgets::pad_key(ui, "R1");
                }
            });
        });
        if let Some(tab) = chosen {
            self.open(tab);
        }
    }

    /// The pad's buttons, once there is a pad.
    fn hints(&self, ctx: &egui::Context) {
        if self.cx.input != Input::Pad && !self.pad.as_ref().is_some_and(Pad::connected) {
            return;
        }
        let p = look::palette(ctx);
        TopBottomPanel::bottom("hints").frame(Frame::new().fill(p.surface).inner_margin(Margin::symmetric(18, 8))).show(ctx, |ui| {
            ui.horizontal(|ui| {
                let say = |ui: &mut egui::Ui, text| {
                    ui.label(RichText::new(text).color(p.muted));
                    ui.add_space(14.0);
                };
                widgets::pad_button(ui, PadButton::Down);
                say(ui, t("hint.press"));
                widgets::pad_button(ui, PadButton::Right);
                say(ui, t("hint.back"));
                widgets::pad_key(ui, "L1");
                widgets::pad_key(ui, "R1");
                say(ui, t("hint.tabs"));
                if !self.focus.bars.is_empty() {
                    widgets::pad_button(ui, PadButton::Up);
                    say(ui, t("hint.task"));
                }
            });
        });
    }

    fn job_card(&mut self, ctx: &egui::Context) {
        let Some((_, job)) = &self.cx.job else { return };
        let p = look::palette(ctx);
        let frame = Frame::new().fill(p.surface).stroke(Stroke::new(1.0_f32, p.line)).inner_margin(Margin::symmetric(18, 12));
        let bars = &mut self.focus.bars;
        TopBottomPanel::bottom("job").frame(frame).show(ctx, |ui| job_row(ui, job, bars));
    }

    fn notice(&mut self, ctx: &egui::Context) {
        let Some(notice) = &self.cx.notice else { return };
        let p = look::palette(ctx);
        let mut close = false;
        TopBottomPanel::top("notice").frame(Frame::new().fill(p.accent_bg).inner_margin(Margin::symmetric(18, 10))).show(ctx, |ui| {
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                let button = button_outside_page(ui, t("notice.close"));
                close = button.clicked();
                self.focus.bars.push(button.id);
                ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
                    ui.add(egui::Label::new(RichText::new(&notice.text).color(if notice.bad { p.bad } else { p.ink })).wrap());
                });
            });
        });
        if close {
            self.cx.notice = None;
        }
    }

    fn content(&mut self, ctx: &egui::Context) {
        widgets::forget_first(ctx);
        let fill = look::palette(ctx).bg;
        CentralPanel::default().frame(Frame::new().fill(fill)).show(ctx, |ui| {
            // with a pad the focus scrolls; dragging and the bar would take the focus themselves, where nobody sees it
            let mouse = self.cx.input == Input::Mouse;
            let shown = if mouse { ScrollBarVisibility::VisibleWhenNeeded } else { ScrollBarVisibility::AlwaysHidden };
            let window = ui.max_rect();
            let play = self.tab == Tab::Play;
            if play {
                self.garden.scene(ui, window);
            }
            let above = Garden::garland_room(window.height());
            let mut area = egui::ScrollArea::vertical().id_salt(self.tab).auto_shrink(false).drag_to_scroll(mouse).scroll_bar_visibility(shown);
            if std::mem::take(&mut self.focus.to_top) {
                area = area.vertical_scroll_offset(0.0);
            }
            area.show(ui, |ui| {
                let top = ui.cursor().top();
                if !play {
                    self.garden.garland(ui, ui.max_rect(), above);
                }
                Frame::new().inner_margin(Margin { left: 18, right: 18, top: above as i8, bottom: 22 }).show(ui, |ui| {
                    ui.set_width(ui.available_width());
                    let epoch = self.focus.epoch;
                    let (page, cx) = self.page();
                    widgets::column(ui, PAGE_WIDTH, |ui| ui.push_id(epoch, |ui| page.show(ui, cx)));
                });
                if !play {
                    ui.spacing_mut().item_spacing.y = 0.0;
                    self.garden.strip(ui, window.height() - (ui.cursor().top() - top));
                }
            });
        });
    }

    /// A window taller than the screen between its bars, or in the middle of all of it, hides the running job at its foot: put right once.
    fn fit_screen(&mut self, ctx: &egui::Context) {
        let Some(screen) = ctx.input(|i| i.viewport().monitor_size) else { return };
        if std::mem::replace(&mut self.fits, true) || self.filled(ctx) {
            return;
        }
        let (size, place) = (ctx.screen_rect().size(), ctx.input(|i| i.viewport().outer_rect.map(|r| r.min)));
        let room = (screen.y - super::BARS).max(super::SMALLEST.y);
        let height = size.y.min(room);
        if size.y > room {
            ctx.send_viewport_cmd(egui::ViewportCommand::InnerSize(egui::vec2(size.x, height)));
        }
        if let Some(at) = place.filter(|at| (0.0..screen.y).contains(&at.y) && at.y + height > room) {
            ctx.send_viewport_cmd(egui::ViewportCommand::OuterPosition(egui::pos2(at.x, room - height)));
        }
    }

    /// Maximized or fullscreen.
    fn filled(&self, ctx: &egui::Context) -> bool {
        ctx.input(|i| i.viewport().maximized.unwrap_or(false) || i.viewport().fullscreen.unwrap_or(false))
    }

    fn keep_size(&mut self, ctx: &egui::Context) {
        if self.game_mode {
            return;
        }
        let maximized = self.filled(ctx);
        let size = ctx.screen_rect().size();
        self.cx.cfg.window = Some(match self.cx.cfg.window {
            Some(before) if maximized => Window { maximized, ..before }, // the size to go back to
            _ => Window { width: size.x, height: size.y, maximized },
        });
    }
}

impl App {
    /// Pads and keys, before egui sees them.
    fn input(&mut self, ctx: &egui::Context, raw: &mut egui::RawInput) {
        self.see_mouse(&raw.events);
        for action in self.pad.as_ref().map(|p| p.take(raw.focused)).unwrap_or_default() {
            self.act(action, &mut raw.events);
        }
        // Escape closes an open list; else it is one step back, and egui must not see it: it would drop the focus
        if !ctx.memory(|m| m.any_popup_open()) {
            let escape = |e: &Event| matches!(e, Event::Key { key: Key::Escape, .. });
            self.back |= raw.events.iter().any(|e| matches!(e, Event::Key { key: Key::Escape, pressed: true, .. }));
            raw.events.retain(|e| !escape(e));
        }
    }

    fn draw(&mut self, ctx: &egui::Context) {
        let style = (self.cx.cfg.look, self.cx.input);
        if self.styled.replace(style) != Some(style) {
            look::apply(ctx, style.0, style.1);
        }
        if std::mem::take(&mut self.back) {
            self.step_back();
        }
        self.told_of_a_newer_version();
        self.ends();
        icons::keep(&mut self.cx);
        self.focus.bars.clear();
        self.header(ctx);
        self.notice(ctx);
        self.hints(ctx);
        self.job_card(ctx);
        self.content(ctx);
        self.focus.forget_switched_off(ctx);
        self.focus.keep(ctx, self.cx.input == Input::Pad, tab_id(self.tab));
        self.fit_screen(ctx);
        self.keep_size(ctx);
        if let Some(tab) = self.cx.go.take() {
            self.open(tab);
        }
    }

    /// Before the program ends: the window's size, and a running job gets time to stop.
    fn close(&mut self) {
        self.cx.change(|_| ());
        let Some((_, job)) = &self.cx.job else { return };
        job.stop(Stop::Pause);
        let asked = Instant::now();
        while !job.finished() && asked.elapsed() < LAST_CALL {
            std::thread::sleep(Duration::from_millis(50));
        }
    }
}

impl eframe::App for App {
    fn raw_input_hook(&mut self, ctx: &egui::Context, raw: &mut egui::RawInput) {
        self.input(ctx, raw);
    }

    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.draw(ctx);
    }

    fn on_exit(&mut self, _gl: Option<&eframe::glow::Context>) {
        self.close();
    }
}

fn tab_id(tab: Tab) -> Id {
    Id::new(("tab", tab))
}

fn tab_text(ui: &egui::Ui, tab: Tab) -> std::sync::Arc<egui::Galley> {
    let font = egui::TextStyle::Button.resolve(ui.style());
    ui.painter().layout_no_wrap(tab.name().into(), font, Color32::PLACEHOLDER)
}

/// The space on both sides of each tab's text: less when the language's words would push the last tab out of the window.
fn tab_side(ui: &egui::Ui, after: f32) -> f32 {
    let tabs = Tab::ALL.len() as f32;
    let words: f32 = Tab::ALL.iter().map(|tab| tab_text(ui, *tab).size().x).sum();
    let room = ui.available_width() - after - words - ui.spacing().item_spacing.x * tabs;
    (room / (tabs * 2.0)).clamp(4.0, ui.spacing().button_padding.x * 0.75)
}

fn tab_button(ui: &mut egui::Ui, tab: Tab, chosen: bool, side: f32) -> egui::Response {
    let p = look::palette(ui.ctx());
    let text = tab_text(ui, tab);
    let (_, rect) = ui.allocate_space(text.size() + egui::vec2(side, ui.spacing().button_padding.y) * 2.0);
    let response = ui.interact(rect, tab_id(tab), Sense::click());
    response.widget_info(|| egui::WidgetInfo::selected(egui::WidgetType::SelectableLabel, true, chosen, tab.name()));
    let color = if chosen { p.accent } else if response.hovered() { p.ink } else { p.muted };
    if chosen {
        ui.painter().rect(rect, look::RADIUS, p.accent_bg, Stroke::new(1.5_f32, p.accent), egui::StrokeKind::Inside);
    }
    ui.painter().galley(rect.center() - text.size() / 2.0, text, color);
    widgets::ring(ui, &response, look::RADIUS);
    response
}

/// A button that is not the page's first control.
fn button_outside_page(ui: &mut egui::Ui, text: &str) -> egui::Response {
    let response = ui.button(text);
    widgets::ring(ui, &response, look::RADIUS);
    response
}

fn job_row(ui: &mut egui::Ui, job: &Job, bars: &mut Vec<Id>) {
    let state = job.snapshot();
    let p = look::palette(ui.ctx());
    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
        if job.stopping() {
            ui.label(RichText::new(t("job.stopping")).color(p.muted));
        } else {
            let cancel = button_outside_page(ui, t("job.cancel"));
            let pause = button_outside_page(ui, t("job.pause"));
            bars.extend([pause.id, cancel.id]);
            if cancel.clicked() {
                job.stop(Stop::Cancel);
            }
            if pause.clicked() {
                job.stop(Stop::Pause);
            }
        }
        ui.with_layout(Layout::top_down(Align::Min), |ui| {
            ui.spacing_mut().item_spacing.y = 5.0;
            ui.horizontal(|ui| {
                ui.label(RichText::new(&state.title).strong());
                ui.add(egui::Label::new(RichText::new(&state.step).color(p.muted)).truncate());
            });
            ui.add(egui::ProgressBar::new(state.overall).fill(p.accent).desired_height(8.0));
            if !state.detail.is_empty() {
                ui.add(egui::Label::new(RichText::new(&state.detail).small().color(p.muted)).truncate());
            }
        });
    });
}

#[cfg(test)]
#[path = "app_tests.rs"]
mod tests;

#[cfg(test)]
#[path = "reach_tests.rs"]
mod reach;
