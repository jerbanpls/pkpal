// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! PKPal's icon in the window: the pictures for the top bar and the Settings page, and what follows when the player chooses another.

use super::{look, Cx};
use crate::care::icon;
use crate::config::Icon;
use crate::jobs::Loader;
use crate::Result;
use eframe::egui::{self, IconData, TextureHandle, TextureOptions, ViewportCommand};
use std::sync::Arc;

pub(super) struct Icons {
    /// By icon, each decoded when it is first shown.
    pictures: [Option<TextureHandle>; Icon::ALL.len()],
    /// The one the window has.
    shown: Icon,
    /// The menu and Steam have still to get it.
    waiting: bool,
    following: Option<Loader<Result<()>>>,
}

pub(super) fn of_window(icon: Icon) -> IconData {
    eframe::icon_data::from_png_bytes(icon::png(icon)).unwrap_or_default()
}

impl Icons {
    pub fn new(shown: Icon) -> Icons {
        Icons { pictures: Default::default(), shown, waiting: false, following: None }
    }

    pub fn picture(&mut self, ctx: &egui::Context, icon: Icon) -> TextureHandle {
        self.pictures[icon as usize].get_or_insert_with(|| look::picture(ctx, icon::png(icon), TextureOptions::LINEAR)).clone()
    }
}

/// Once a picture: the window's icon at once, the menu's and Steam's in the background, one change after the other.
pub(super) fn keep(cx: &mut Cx) {
    let chosen = cx.cfg.icon;
    if cx.icons.shown != chosen {
        cx.icons.shown = chosen;
        cx.icons.waiting = cx.keeps_settings(); // a window that writes nothing changes nothing outside either
        cx.ctx.send_viewport_cmd(ViewportCommand::Icon(Some(Arc::new(of_window(chosen)))));
    }
    if let Some(done) = cx.icons.following.as_ref().and_then(Loader::get) {
        cx.icons.following = None;
        cx.ok(done);
    }
    if cx.icons.waiting && cx.icons.following.is_none() {
        cx.icons.waiting = false;
        cx.icons.following = Some(Loader::start(cx.wake(), move || icon::follow(chosen)));
    }
}
