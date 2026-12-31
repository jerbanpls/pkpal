// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The picture quality presets, and the one a new install starts with.

use super::settings::{self, File, Key};
use crate::Result;
use std::path::Path;

const fn controls(section: &'static str, key: &'static str) -> Key {
    Key(File::Controls, section, key)
}

pub const PRESET: Key = controls("display", "quality_preset");
pub const LOD: Key = controls("display", "lod_bias");
pub const ANISOTROPY: Key = controls("display", "anisotropy");
pub const SHADOWS: Key = controls("display", "shadow_quality");
pub const SCALE: Key = controls("display", "render_scale");
pub const FPS: Key = controls("display", "fps_limit");
pub const SMOOTHING: Key = controls("upscale", "aa");

/// What the F1 page's presets set (runtime/games/pkp/render/pkp_quality.cpp): detail, filtering, shadows, smoothing, and for the
/// device presets render scale and frame limit.
pub type Preset = (&'static str, &'static str, [&'static str; 4], Option<[&'static str; 2]>);
pub const PRESETS: [Preset; 7] = [
    ("switch2", "Switch 2", ["0", "0", "default", "off"], None),
    ("high", "settings.high", ["-0.5", "8", "high", "smaa_high"], None),
    ("ultra", "settings.ultra", ["-1", "16", "very_high", "smaa_ultra"], None),
    ("steamdeck", "Steam Deck", ["0", "4", "default", "off"], Some(["75", "40"])),
    ("legion_go_s", "Legion Go S", ["0", "8", "default", "off"], Some(["80", "60"])),
    ("laptop", "settings.laptop", ["0", "4", "default", "off"], Some(["75", "60"])),
    ("desktop", "settings.desktop", ["-0.5", "16", "very_high", "smaa_high"], Some(["auto", "60"])),
];

pub fn sets_frame(preset: &str) -> bool {
    PRESETS.iter().any(|p| p.0 == preset && p.3.is_some())
}

/// What picking a preset writes. A device preset takes its render scale and frame limit with it when another one follows, or "High"
/// would stay as coarse as "Laptop".
pub fn preset_lines(before: &str, (id, _, [lod, filtering, shadows, smoothing], frame): &Preset) -> Vec<(Key, Option<&'static str>)> {
    let mut lines = vec![(PRESET, Some(*id)), (LOD, Some(*lod)), (ANISOTROPY, Some(*filtering)), (SHADOWS, Some(*shadows)), (SMOOTHING, Some(*smoothing))];
    if let Some([scale, fps]) = frame.or(sets_frame(before).then_some(["auto", "60"])) {
        lines.extend([(SCALE, Some(scale)), (FPS, Some(fps))]);
    }
    lines
}

/// A new install on built-in graphics starts with "Laptop" in place of the console's picture: the game has written its settings and
/// the player has not chosen yet.
pub fn start_as_laptop(game_dir: &Path) -> Result<()> {
    let laptop = PRESETS.iter().find(|p| p.0 == "laptop").expect("a preset of the table");
    settings::set(game_dir, &preset_lines("", laptop))
}
