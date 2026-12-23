// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The garden around the pages: a whole scene behind Play; on the others a garland at the top and a low strip of hills and flowers at
//! the end. The pictures come from tools/art/draw_backgrounds.py and stand still, so an idle window stays idle.
//!
//! No text stands on it: Play has its words on a card, and elsewhere the garland and the strip have room of their own.

use super::look;
use eframe::egui::{self, pos2, vec2, Color32, Rect, TextureHandle, TextureOptions, TextureWrapMode, Theme, Ui};

#[derive(Clone, Copy)]
enum Piece {
    Sky,
    Garden,
    Strip,
    Garland,
}

/// By piece; the night first.
const PICTURES: [[&[u8]; 2]; 4] = [
    [include_bytes!("../../assets/garden/sky-night.png"), include_bytes!("../../assets/garden/sky-day.png")],
    [include_bytes!("../../assets/garden/garden-night.png"), include_bytes!("../../assets/garden/garden-day.png")],
    [include_bytes!("../../assets/garden/strip-night.png"), include_bytes!("../../assets/garden/strip-day.png")],
    [include_bytes!("../../assets/garden/garland-night.png"), include_bytes!("../../assets/garden/garland-day.png")],
];
/// The height of the strip in a window as wide as the drawing.
const STRIP: f32 = 104.0;
const LOWEST_STRIP: f32 = 44.0;
/// How much of Play the hills and flowers may take.
const GROUND: f32 = 0.48;
const ALL: Rect = Rect::from_min_max(pos2(0.0, 0.0), pos2(1.0, 1.0));

/// Each picture is decoded when it is first shown, and kept.
#[derive(Default)]
pub(super) struct Garden([[Option<TextureHandle>; 2]; 4]);

impl Garden {
    fn picture(&mut self, ctx: &egui::Context, piece: Piece) -> &TextureHandle {
        let day = usize::from(ctx.theme() == Theme::Light);
        self.0[piece as usize][day].get_or_insert_with(|| {
            let options = TextureOptions { wrap_mode: TextureWrapMode::MirroredRepeat, ..TextureOptions::LINEAR };
            look::picture(ctx, PICTURES[piece as usize][day], options)
        })
    }

    /// Side by side from the left, as wide as `rect`; `tall`: the height of the whole picture, of which `rect` may show the upper part.
    fn row(&mut self, ui: &Ui, piece: Piece, rect: Rect, tall: f32) {
        let picture = self.picture(ui.ctx(), piece);
        let one = tall * picture.aspect_ratio();
        ui.painter().image(picture.id(), rect, Rect::from_min_max(ALL.min, pos2(rect.width() / one, rect.height() / tall)), Color32::WHITE);
    }

    /// The scene behind Play.
    pub fn scene(&mut self, ui: &Ui, rect: Rect) {
        let sky = self.picture(ui.ctx(), Piece::Sky);
        // covers the window from the top: what is too much goes at the bottom, or on both sides
        let size = sky.size_vec2();
        let seen = rect.size() / (rect.width() / size.x).max(rect.height() / size.y) / size;
        let left = (1.0 - seen.x) / 2.0;
        ui.painter().image(sky.id(), rect, Rect::from_min_size(pos2(left, 0.0), seen), Color32::WHITE);
        let tall = rect.width() / self.picture(ui.ctx(), Piece::Garden).aspect_ratio();
        let ground = Rect::from_min_max(pos2(rect.left(), rect.bottom() - tall.min(rect.height() * GROUND)), rect.max);
        self.row(ui, Piece::Garden, ground, tall);
        self.garland(ui, rect, Self::garland_room(rect.height()) * 1.5);
    }

    /// The room a page leaves for its garland: none beyond the usual margin in the smallest window.
    pub fn garland_room(height: f32) -> f32 {
        (22.0 + (height - 420.0) * 0.12).clamp(22.0, 64.0)
    }

    pub fn garland(&mut self, ui: &Ui, page: Rect, tall: f32) {
        self.row(ui, Piece::Garland, Rect::from_min_size(page.min, vec2(page.width(), tall)), tall);
    }

    /// After the last control: at the window's lower edge, or where a longer page ends. `free`: the window's height the page left over.
    pub fn strip(&mut self, ui: &mut Ui, free: f32) {
        let tall = STRIP * (ui.available_width() / 1280.0).clamp(0.8, 1.5);
        // little room left over: a smaller garden, or none, rather than a cut one or a page that scrolls for it alone
        let height = if free > 0.0 { free.min(tall) } else { tall };
        ui.add_space((free - height).max(0.0));
        let (rect, _) = ui.allocate_exact_size(vec2(ui.available_width(), height), egui::Sense::hover());
        if height >= LOWEST_STRIP {
            self.row(ui, Piece::Strip, rect, height);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_pictures_are_small_and_every_graphics_card_can_take_them() {
        let bytes: usize = PICTURES.iter().flatten().map(|p| p.len()).sum();
        assert!(bytes < 600_000, "{bytes}");
        for png in PICTURES.iter().flatten() {
            let size = eframe::icon_data::from_png_bytes(png).unwrap();
            assert!(size.width <= 2048 && size.height <= 2048);
        }
    }
}
