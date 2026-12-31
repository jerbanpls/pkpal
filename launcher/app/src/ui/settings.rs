// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Settings, and Help below them: logs, repair, Steam, updates, about.

use super::help::Help;
use super::overlay::{Answer, Overlay, Shown};
use super::picker::Picker;
use super::{look, settings_gameplay, widgets, Cx, Page, Tab};
use crate::config::{Icon, Look};
use crate::i18n::{self, t, tf, LANGUAGES};
use crate::jobs::{Loader, Outcome};
use crate::players::extras;
use crate::players::settings::{self, File, Key};
use crate::Result;
use eframe::egui;
use std::collections::HashMap;

/// The names the runtime takes for the game's language, each written in itself.
const GAME_LANGUAGES: [(&str, &str); 14] = [
    ("AmericanEnglish", "English (US)"),
    ("BritishEnglish", "English (UK)"),
    ("Japanese", "日本語"),
    ("French", "Français"),
    ("CanadianFrench", "Français (Canada)"),
    ("German", "Deutsch"),
    ("Spanish", "Español"),
    ("LatinAmericanSpanish", "Español (Latinoamérica)"),
    ("Italian", "Italiano"),
    ("Dutch", "Nederlands"),
    ("Korean", "한국어"),
    ("SimplifiedChinese", "简体中文"),
    ("TraditionalChinese", "繁體中文"),
    ("BrazilianPortuguese", "Português (Brasil)"),
];

const fn controls(section: &'static str, key: &'static str) -> Key {
    Key(File::Controls, section, key)
}

pub(super) const LANGUAGE: Key = controls("tweaks", "language");
const WINDOW: Key = controls("display", "window_mode");
const WIDTH: Key = controls("display", "width");
const HEIGHT: Key = controls("display", "height");
const PRESET: Key = controls("display", "quality_preset");
const LOD: Key = controls("display", "lod_bias");
const ANISOTROPY: Key = controls("display", "anisotropy");
const SHADOWS: Key = controls("display", "shadow_quality");
const SCALE: Key = controls("display", "render_scale");
const FPS: Key = controls("display", "fps_limit");
const VSYNC: Key = controls("display", "vsync");
const SHADER_NOTE: Key = controls("display", "shader_note");
const UPSCALER: Key = controls("upscale", "mode");
const SMOOTHING: Key = controls("upscale", "aa");
const VOLUME: Key = controls("audio", "volume");
/// pkp.ini's volume beats controls.ini, so where it is set both are written.
const VOLUME_PKP: Key = Key(File::Game, "audio", "volume");
const ICONS: Key = controls("prompts", "style");
const CONTROLLER: Key = controls("pad", "controller");
const SAVE_DIR: Key = Key(File::Game, "fs", "save_dir");

const KEYS: [Key; 11] = [LANGUAGE, WINDOW, WIDTH, HEIGHT, PRESET, FPS, VSYNC, SHADER_NOTE, UPSCALER, ICONS, CONTROLLER];

/// What the F1 page's presets set (runtime/games/pkp/render/pkp_quality.cpp): detail, filtering, shadows, smoothing, and for the
/// device presets render scale and frame limit.
type Preset = (&'static str, &'static str, [&'static str; 4], Option<[&'static str; 2]>);
const PRESETS: [Preset; 7] = [
    ("switch2", "Switch 2", ["0", "0", "default", "off"], None),
    ("high", "settings.high", ["-0.5", "8", "high", "smaa_high"], None),
    ("ultra", "settings.ultra", ["-1", "16", "very_high", "smaa_ultra"], None),
    ("steamdeck", "Steam Deck", ["0", "4", "default", "off"], Some(["75", "40"])),
    ("legion_go_s", "Legion Go S", ["0", "8", "default", "off"], Some(["80", "60"])),
    ("laptop", "settings.laptop", ["0", "4", "default", "off"], Some(["75", "60"])),
    ("desktop", "settings.desktop", ["-0.5", "16", "very_high", "smaa_high"], Some(["auto", "60"])),
];

fn sets_frame(preset: &str) -> bool {
    PRESETS.iter().any(|p| p.0 == preset && p.3.is_some())
}

/// What picking a preset writes. A device preset takes its render scale and frame limit with it when another one follows, or "High"
/// would stay as coarse as "Laptop".
fn preset_lines(before: &str, (id, _, [lod, filtering, shadows, smoothing], frame): &Preset) -> Vec<(Key, Option<&'static str>)> {
    let mut lines = vec![(PRESET, Some(*id)), (LOD, Some(*lod)), (ANISOTROPY, Some(*filtering)), (SHADOWS, Some(*shadows)), (SMOOTHING, Some(*smoothing))];
    if let Some([scale, fps]) = frame.or(sets_frame(before).then_some(["auto", LIMITS.2])) {
        lines.extend([(SCALE, Some(scale)), (FPS, Some(fps))]);
    }
    lines
}

/// A setting with its choices: name, key, what the game does when the file says nothing, and the values with their names. A name that
/// begins with "settings." is a text of ours.
struct Choice(&'static str, Key, &'static str, &'static [(&'static str, &'static str)]);
const WINDOWS: Choice = Choice(
    "settings.window",
    WINDOW,
    "windowed",
    &[("windowed", "settings.windowed"), ("borderless", "settings.borderless"), ("exclusive", "settings.exclusive")],
);
const LIMITS: Choice = Choice(
    "settings.frame_limit",
    FPS,
    "60",
    &[("30", "30"), ("40", "40"), ("60", "60"), ("120", "120"), ("auto", "settings.auto"), ("0", "settings.no_limit")],
);
const UPSCALERS: Choice = Choice(
    "settings.upscaler",
    UPSCALER,
    "off",
    &[("off", "settings.off"), ("nearest", "settings.nearest"), ("fsr1", "FSR 1"), ("fsr3", "FSR 3"), ("sgsr2", "SGSR 2")],
);
const ICON_SETS: Choice = Choice(
    "settings.icons",
    ICONS,
    "auto",
    &[
        ("auto", "settings.auto"),
        ("switch", "Switch"),
        ("xbox", "Xbox"),
        ("playstation", "PlayStation"),
        ("steamdeck", "Steam Deck"),
        ("steam", "Steam Controller"),
        ("switch2", "Nintendo Switch 2"),
        ("keyboard", "settings.keyboard"),
    ],
);
const CONTROLLERS: Choice =
    Choice("settings.controller", CONTROLLER, "all", &[("all", "settings.all_controllers"), ("1", "1"), ("2", "2"), ("3", "3"), ("4", "4")]);
const SIZES: [&str; 5] = ["1280x720", "1280x800", "1920x1080", "2560x1440", "3840x2160"];

fn named(name: &'static str) -> &'static str {
    if name.starts_with("settings.") { t(name) } else { name }
}

#[derive(Clone)]
pub(super) enum Tag {
    SaveFolder,
}

pub(super) type Values = HashMap<(&'static str, &'static str), String>;

fn read(dir: &std::path::Path) -> Result<Values> {
    let mut values = Values::new();
    let extras = extras::all().iter().map(settings_gameplay::key);
    for key in KEYS.into_iter().chain([SAVE_DIR, settings_gameplay::VANILLA]).chain(extras) {
        if let Some(value) = settings::get(dir, key)? {
            values.insert((key.1, key.2), value.trim().to_string());
        }
    }
    // [audio] volume is in both files; the one of pkp.ini has a place of its own
    for (place, key) in [("audio", VOLUME), ("pkp", VOLUME_PKP)] {
        if let Some(value) = settings::get(dir, key)? {
            values.insert((place, "volume"), value.trim().to_string());
        }
    }
    Ok(values)
}

#[derive(Default)]
pub struct SettingsPage {
    pub(super) values: Option<Loader<Result<Values>>>,
    pub(super) overlay: Overlay<Tag>,
    pub(super) help: Help,
}

impl SettingsPage {
    fn load(&mut self, cx: &mut Cx) {
        let dir = cx.game_dir.clone();
        Loader::again(&mut self.values, cx.wake(), move || read(&dir));
    }

    pub(super) fn write(&mut self, cx: &mut Cx, lines: &[(Key, Option<&str>)]) {
        cx.ok(settings::set(&cx.game_dir, lines));
        self.load(cx);
    }

    /// One setting with its choices: its name, its key, and what the game does when the file says nothing.
    fn row(&mut self, ui: &mut egui::Ui, cx: &mut Cx, v: &Values, (name, key, def): (&str, Key, &str), all: &[(&str, &str)]) -> Option<String> {
        let now = v.get(&(key.1, key.2)).map_or(def, String::as_str);
        let all: Vec<(String, &str)> = all.iter().map(|(value, text)| (value.to_string(), *text)).collect();
        let chosen = widgets::options(ui, name, &now.to_ascii_lowercase(), &all.iter().map(|(v, t)| (v.to_ascii_lowercase(), *t)).collect::<Vec<_>>())?;
        let exact = all.iter().find(|(value, _)| value.eq_ignore_ascii_case(&chosen)).map(|(value, _)| value.clone())?;
        self.write(cx, &[(key, Some(&exact))]);
        Some(exact)
    }

    fn choice(&mut self, ui: &mut egui::Ui, cx: &mut Cx, v: &Values, choice: &Choice) -> Option<String> {
        let all: Vec<(&str, &str)> = choice.3.iter().map(|(value, name)| (*value, named(name))).collect();
        self.row(ui, cx, v, (named(choice.0), choice.1, choice.2), &all)
    }

    /// A setting that is on or off: its name, its key, and what the game does when the file says nothing.
    fn toggle(&mut self, ui: &mut egui::Ui, cx: &mut Cx, v: &Values, (name, key, def): (&str, Key, bool)) {
        let mut on = v.get(&(key.1, key.2)).map_or(def, |now| matches!(now.as_str(), "1" | "true"));
        if widgets::switch(ui, &mut on, name).changed() {
            self.write(cx, &[(key, Some(if on { "1" } else { "0" }))]);
        }
    }

    fn picture(&mut self, ui: &mut egui::Ui, cx: &mut Cx, v: &Values) {
        self.choice(ui, cx, v, &WINDOWS);
        let get = |key: Key, def: &str| v.get(&(key.1, key.2)).map_or_else(|| def.to_string(), Clone::clone);
        let now = format!("{}x{}", get(WIDTH, "1280"), get(HEIGHT, "720"));
        let sizes = SIZES.map(|s| (s.to_string(), s));
        if let Some(size) = widgets::options(ui, t("settings.resolution"), &now, &sizes) {
            let (w, h) = size.split_once('x').unwrap_or(("1280", "720"));
            self.write(cx, &[(WIDTH, Some(w)), (HEIGHT, Some(h))]);
        }
        let preset = get(PRESET, "switch2");
        let names: Vec<(&str, &str)> = PRESETS
            .iter()
            .map(|p| (p.0, named(p.1)))
            .chain((preset == "custom").then_some(("custom", t("settings.custom"))))
            .collect();
        let all: Vec<(String, &str)> = names.iter().map(|(a, b)| (a.to_string(), *b)).collect();
        if let Some(chosen) = widgets::options(ui, t("settings.quality"), &preset, &all) {
            if let Some(to) = PRESETS.iter().find(|p| p.0 == chosen) {
                self.write(cx, &preset_lines(&preset, to));
            }
        }
        if self.choice(ui, cx, v, &LIMITS).is_some() && sets_frame(&preset) {
            self.write(cx, &[(PRESET, Some("custom"))]); // a device preset sets the limit: changed by hand, it is no longer that preset
        }
        self.toggle(ui, cx, v, (t("settings.vsync"), VSYNC, false));
        self.choice(ui, cx, v, &UPSCALERS);
        self.toggle(ui, cx, v, (t("settings.shader_note"), SHADER_NOTE, true));
    }

    fn sound_and_pad(&mut self, ui: &mut egui::Ui, cx: &mut Cx, v: &Values) {
        let text = v.get(&("pkp", "volume")).or_else(|| v.get(&("audio", "volume")));
        let now = (text.and_then(|t| t.parse::<f32>().ok()).unwrap_or(1.0).clamp(0.0, 1.0) * 100.0).round() as i32;
        let mut wanted = now;
        ui.label(tf("settings.volume", &[("percent", &now)]));
        ui.horizontal(|ui| {
            if widgets::button(ui, "-").clicked() {
                wanted = (now - 10).max(0);
            }
            ui.add(egui::ProgressBar::new(now as f32 / 100.0).fill(look::palette(ui.ctx()).accent).desired_width(220.0));
            if widgets::button(ui, "+").clicked() {
                wanted = (now + 10).min(100);
            }
        });
        if wanted != now {
            let value = (wanted as f32 / 100.0).to_string();
            let mut lines = vec![(VOLUME, Some(value.as_str()))];
            if v.contains_key(&("pkp", "volume")) {
                lines.push((VOLUME_PKP, Some(value.as_str())));
            }
            self.write(cx, &lines);
        }
        self.choice(ui, cx, v, &ICON_SETS);
        self.choice(ui, cx, v, &CONTROLLERS);
    }

    fn game(&mut self, ui: &mut egui::Ui, cx: &mut Cx, v: &Values) {
        let mut languages = vec![("auto", t("settings.system"))];
        languages.extend(GAME_LANGUAGES);
        self.row(ui, cx, v, (t("settings.game_language"), LANGUAGE, "auto"), &languages);
        let folder = v.get(&(SAVE_DIR.1, SAVE_DIR.2)).cloned().unwrap_or_default();
        if widgets::value(ui, t("settings.save_folder"), &folder, t("settings.save_folder_default")).clicked() {
            let start = Some(crate::paths::save_dir(&cx.game_dir));
            self.overlay.pick(Tag::SaveFolder, Picker::folder(t("settings.save_folder"), start));
        }
        widgets::note(ui, t("settings.more_in_game"));
    }

    fn launcher(ui: &mut egui::Ui, cx: &mut Cx) {
        let mut languages = vec![(String::new(), t("settings.system"))];
        languages.extend(LANGUAGES.iter().map(|l| (l.code.to_string(), l.name)));
        if let Some(code) = widgets::options(ui, t("settings.launcher_language"), &cx.cfg.language.clone(), &languages) {
            i18n::set(&code);
            cx.change(|cfg| cfg.language = code.clone());
        }
        let looks = [(Look::System, t("settings.system")), (Look::Dark, t("settings.dark")), (Look::Light, t("settings.light"))];
        if let Some(look) = widgets::options(ui, t("settings.look"), &cx.cfg.look, &looks) {
            cx.change(|cfg| cfg.look = look);
        }
        let mut icon = cx.cfg.icon;
        ui.label(t("settings.icon"));
        ui.horizontal_wrapped(|ui| {
            for (one, name) in [(Icon::Leaf, t("settings.icon_leaf")), (Icon::Flower, t("settings.icon_flower")), (Icon::Bouquet, t("settings.icon_bouquet")), (Icon::Pal, "PKPal")] {
                let picture = cx.icons.picture(ui.ctx(), one);
                widgets::choose_picture(ui, &mut icon, one, &picture, name);
            }
        });
        if icon != cx.cfg.icon {
            cx.change(|cfg| cfg.icon = icon);
        }
        let mut minimize = cx.cfg.minimize_on_play;
        if widgets::switch(ui, &mut minimize, t("settings.minimize")).changed() {
            cx.change(|cfg| cfg.minimize_on_play = minimize);
        }
    }

    pub(super) fn answer(&mut self, cx: &mut Cx, tag: Tag, answer: Answer) {
        let (Tag::SaveFolder, Answer::Path(folder)) = (tag, answer) else { return };
        let folder = folder.to_string_lossy().replace('\\', "/");
        self.write(cx, &[(SAVE_DIR, Some(&folder))]);
    }
}

impl Page for SettingsPage {
    fn opened(&mut self, cx: &mut Cx) {
        self.load(cx);
        self.help.load(cx);
    }

    fn job_ended(&mut self, cx: &mut Cx, _title: &'static str, _outcome: &Outcome) {
        self.load(cx);
        self.help.load(cx);
    }

    fn back(&mut self, _cx: &mut Cx) -> bool {
        self.overlay.back() || self.help.back()
    }

    fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) {
        match self.overlay.show(ui, cx) {
            Shown::Asking => return,
            Shown::Answered(tag, answer) => self.answer(cx, tag, answer),
            Shown::Page => (),
        }
        if self.help.asking(ui, cx) {
            return;
        }
        widgets::heading(ui, Tab::Settings.name());
        match self.values.as_ref().and_then(Loader::get) {
            None => widgets::note(ui, t("ui.reading")),
            Some(Err(e)) => widgets::problem(ui, &e.text()),
            Some(Ok(v)) => {
                let free = cx.game.is_none() && !cx.busy();
                ui.add_enabled_ui(free, |ui| {
                    widgets::section(ui, t("settings.game"), |ui| self.game(ui, cx, &v));
                    widgets::section(ui, t("settings.gameplay"), |ui| self.gameplay(ui, cx, &v));
                    widgets::section(ui, t("settings.picture"), |ui| self.picture(ui, cx, &v));
                    widgets::section(ui, t("settings.sound_pad"), |ui| self.sound_and_pad(ui, cx, &v));
                });
            }
        }
        widgets::section(ui, t("settings.launcher"), |ui| Self::launcher(ui, cx));
        self.help.show(ui, cx);
    }
}

#[cfg(test)]
#[path = "settings_tests.rs"]
mod tests;
