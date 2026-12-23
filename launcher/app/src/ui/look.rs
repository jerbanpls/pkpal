// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! PKPal's look, a garden by night and by day (its pictures: garden.rs). Sizes come in two steps, for the mouse and for the pad.

use super::Input;
use crate::config::Look;
use crate::i18n;
use eframe::egui::{self, vec2, Color32, CornerRadius, FontData, FontDefinitions, FontFamily, FontId, Stroke, TextStyle, TextureFilter, TextureHandle, TextureOptions, Theme, Visuals};
use std::sync::Arc;

const WORDMARK: &[u8] = include_bytes!("../../assets/fonts/Fredoka-SemiBold-latin.ttf");
/// Chinese, Japanese and Korean: the characters of the usual national sets, in the shapes used in China.
const CJK: &[u8] = include_bytes!("../../assets/fonts/NotoSansCJK-subset.otf");

pub const RADIUS: u8 = 14;
pub const CARD_RADIUS: u8 = 22;

pub struct Palette {
    pub bg: Color32,
    /// Cards, buttons, the bars.
    pub surface: Color32,
    pub ink: Color32,
    pub muted: Color32,
    /// Around cards and between things.
    pub line: Color32,
    /// Around what can be used.
    pub edge: Color32,
    pub accent: Color32,
    /// On the accent.
    pub accent_ink: Color32,
    /// The lower side of the main button.
    pub accent_deep: Color32,
    /// Something chosen, under the pointer or pressed.
    pub accent_bg: Color32,
    /// Where the pad or the keyboard is.
    pub focus: Color32,
    pub bad: Color32,
    /// Fields to write in, and what a bar has yet to fill.
    pub well: Color32,
    /// A button with the focus or the finger on it; the focus has its ring besides.
    pub pressed: Color32,
    pub shadow: Color32,
}

const fn rgb(hex: u32) -> Color32 {
    Color32::from_rgb((hex >> 16) as u8, (hex >> 8) as u8, hex as u8)
}

const NIGHT: Palette = Palette {
    bg: rgb(0x1a1d40),
    surface: rgb(0x272c59),
    ink: rgb(0xfdf3cf),
    muted: rgb(0xc5c9ec),
    line: rgb(0x3b4178),
    edge: rgb(0x8d93cf),
    accent: rgb(0x9ddf9a),
    accent_ink: rgb(0x14263a),
    accent_deep: rgb(0x5aa56b),
    accent_bg: rgb(0x2c4a5c),
    focus: rgb(0xff9ec4),
    bad: rgb(0xffa9a3),
    well: rgb(0x14172f),
    pressed: rgb(0x343a72),
    shadow: Color32::from_black_alpha(70),
};

const DAY: Palette = Palette {
    bg: rgb(0xfdf9e8),
    surface: rgb(0xffffff),
    ink: rgb(0x26402c),
    muted: rgb(0x52685a),
    line: rgb(0xdfe8cc),
    edge: rgb(0x6f8f6c),
    accent: rgb(0x2f7a42),
    accent_ink: rgb(0xffffff),
    accent_deep: rgb(0x1f5630),
    accent_bg: rgb(0xe2f4d6),
    focus: rgb(0xc72f77),
    bad: rgb(0xab2f2a),
    well: rgb(0xf6f3df),
    pressed: rgb(0xf6f3df),
    shadow: Color32::from_rgba_premultiplied(8, 14, 6, 34),
};

/// The colours in use.
pub fn palette(ctx: &egui::Context) -> &'static Palette {
    of(ctx.theme())
}

fn of(theme: Theme) -> &'static Palette {
    match theme {
        Theme::Dark => &NIGHT,
        Theme::Light => &DAY,
    }
}

pub fn wordmark(size: f32) -> FontId {
    FontId::new(size, FontFamily::Name("wordmark".into()))
}

/// A title in the letters of the name PKPal. They have no accents, so a language with them keeps the usual ones for all its titles.
pub fn title(size: f32) -> FontId {
    if i18n::plain_latin() { wordmark(size) } else { FontId::proportional(size) }
}

pub fn install_fonts(ctx: &egui::Context) {
    ctx.set_fonts(fonts());
}

pub fn fonts() -> FontDefinitions {
    let mut fonts = FontDefinitions::default();
    fonts.font_data.insert("cjk".into(), Arc::new(FontData::from_static(CJK)));
    fonts.font_data.insert("wordmark".into(), Arc::new(FontData::from_static(WORDMARK)));
    for family in [FontFamily::Proportional, FontFamily::Monospace] {
        fonts.families.entry(family).or_default().push("cjk".into()); // last: only for what the others lack
    }
    fonts.families.insert(FontFamily::Name("wordmark".into()), vec!["wordmark".into()]);
    fonts
}

/// A PNG, sharp also when it is drawn small.
pub(super) fn picture(ctx: &egui::Context, png: &[u8], options: TextureOptions) -> TextureHandle {
    let png = eframe::icon_data::from_png_bytes(png).unwrap_or_default();
    let image = egui::ColorImage { size: [png.width as usize, png.height as usize], pixels: png.rgba.as_chunks().0.iter().map(blended).collect() };
    ctx.load_texture("picture", image, options.with_mipmap_mode(Some(TextureFilter::Linear)))
}

/// egui's own conversion multiplies in linear light, while the window blends in gamma: soft edges would get a pale rim.
fn blended([r, g, b, a]: &[u8; 4]) -> Color32 {
    let part = |c: &u8| (u16::from(*c) * u16::from(*a) / 255) as u8;
    Color32::from_rgba_premultiplied(part(r), part(g), part(b), *a)
}

fn visuals(theme: Theme) -> Visuals {
    let p = of(theme);
    let mut v = theme.default_visuals();
    v.override_text_color = Some(p.ink);
    v.hyperlink_color = p.accent;
    v.error_fg_color = p.bad;
    (v.panel_fill, v.window_fill, v.faint_bg_color) = (p.bg, p.surface, p.surface);
    v.extreme_bg_color = p.well;
    v.window_stroke = Stroke::new(1.0_f32, p.line);
    v.selection.bg_fill = p.accent.gamma_multiply(0.35);
    v.selection.stroke = Stroke::new(1.0_f32, p.accent);
    v.widgets.noninteractive.bg_stroke = Stroke::new(1.0_f32, p.line);
    let states = [(&mut v.widgets.inactive, p.surface, p.edge), (&mut v.widgets.hovered, p.accent_bg, p.accent), (&mut v.widgets.active, p.pressed, p.edge), (&mut v.widgets.open, p.accent_bg, p.edge)];
    for (state, fill, edge) in states {
        (state.bg_fill, state.weak_bg_fill) = (fill, fill);
        state.bg_stroke = Stroke::new(1.0_f32, edge);
        state.fg_stroke = Stroke::new(1.5_f32, p.ink);
        state.corner_radius = CornerRadius::same(RADIUS);
        state.expansion = 0.0; // nothing moves under the pointer
    }
    v
}

/// The whole style; called when the look or the input changes.
pub fn apply(ctx: &egui::Context, look: Look, input: Input) {
    ctx.set_theme(match look {
        Look::System => egui::ThemePreference::System,
        Look::Dark => egui::ThemePreference::Dark,
        Look::Light => egui::ThemePreference::Light,
    });
    ctx.set_visuals_of(Theme::Dark, visuals(Theme::Dark));
    ctx.set_visuals_of(Theme::Light, visuals(Theme::Light));
    let pad = input == Input::Pad;
    let (small, body, heading) = if pad { (16.0, 20.0, 32.0) } else { (13.0, 15.5, 25.0) };
    ctx.all_styles_mut(|s| {
        for (style, size) in [(TextStyle::Small, small), (TextStyle::Body, body), (TextStyle::Button, body), (TextStyle::Heading, heading)] {
            s.text_styles.insert(style, FontId::proportional(size));
        }
        s.text_styles.insert(TextStyle::Monospace, FontId::monospace(small));
        s.spacing.button_padding = if pad { vec2(22.0, 12.0) } else { vec2(16.0, 8.0) };
        s.spacing.item_spacing = if pad { vec2(14.0, 14.0) } else { vec2(10.0, 10.0) };
        s.spacing.interact_size.y = if pad { 48.0 } else { 34.0 };
        s.spacing.icon_width = body * 1.3;
        s.spacing.icon_spacing = body * 0.5;
        s.interaction.selectable_labels = false; // text to copy gets a button
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::{Texts, LANGUAGES};

    #[test]
    fn every_character_of_every_language_can_be_drawn() {
        let ctx = egui::Context::default();
        install_fonts(&ctx);
        let _ = ctx.run(egui::RawInput::default(), |_| ());
        let font = FontId::proportional(16.0);
        let missing = |text: &str| text.chars().filter(|c| !ctx.fonts(|f| f.has_glyph(&font, *c))).collect::<String>();
        for l in LANGUAGES {
            let file = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join(format!("../i18n/{}.json", l.code));
            let texts: Texts = serde_json::from_str(&std::fs::read_to_string(file).unwrap()).unwrap();
            for (key, text) in texts.iter().filter(|(key, _)| !key.starts_with('_')) {
                assert_eq!(missing(text), "", "{}.json: {key}", l.code);
            }
            assert_eq!(missing(l.name), "", "the name of {}", l.code);
        }
        // what a player's name or a folder may hold: kana, hangul, simplified and traditional characters, full-width signs
        assert_eq!(missing("あいうアイウ直骨漢字 가나다힘뷁 简体繁體龜龟 、。「」（）！？～"), "뷁", "a rare syllable is not in the usual set");
    }

    fn contrast(a: Color32, b: Color32) -> f32 {
        let light = |c: Color32| egui::Rgba::from(c).intensity() + 0.05;
        light(a).max(light(b)) / light(a).min(light(b))
    }

    #[test]
    fn text_stands_out_from_its_ground() {
        for p in [&NIGHT, &DAY] {
            let mut texts = vec![(p.muted, p.bg), (p.muted, p.surface), (p.accent_ink, p.accent), (p.accent, p.surface), (p.accent, p.accent_bg)];
            texts.extend([p.bg, p.surface, p.accent_bg, p.well, p.pressed].map(|ground| (p.ink, ground)));
            texts.extend([p.bg, p.surface, p.accent_bg].map(|ground| (p.bad, ground)));
            for (text, ground) in texts {
                assert!(contrast(text, ground) >= 4.5, "{text:?} on {ground:?}: {}", contrast(text, ground));
            }
            for ground in [p.bg, p.surface, p.accent_bg] {
                for (name, mark) in [("accent", p.accent), ("edge", p.edge), ("focus", p.focus)] {
                    assert!(contrast(mark, ground) >= 3.0, "{name} on {ground:?}: {}", contrast(mark, ground));
                }
            }
        }
    }
}
