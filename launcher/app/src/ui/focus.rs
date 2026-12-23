// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Where the pad is: something always has the focus, Y leads to the job card and the message, and a control that was switched off
//! takes it nowhere.

use super::widgets;
use eframe::egui::{self, Id, Key};
use std::collections::HashSet;

#[derive(Default)]
pub(super) struct Focus {
    /// The focus goes to the page's first control with this picture.
    pub again: bool,
    /// The first control it was given, until the player moves on: what a page still reads may come in above it.
    pub(super) given: Option<Id>,
    /// The page is shown from its top with the next picture.
    pub to_top: bool,
    /// The buttons of the job card and the message in the last picture.
    pub bars: Vec<Id>,
    /// The page's controls that could be used so far.
    pub(super) enabled: HashSet<Id>,
    /// The page's ids are made of it.
    pub epoch: u32,
}

impl Focus {
    /// From the page to the first button of the job card or the message, then to the next, then back to the page.
    pub fn step_to_bars(&mut self, ctx: &egui::Context) {
        let at = ctx.memory(|m| m.focused()).and_then(|id| self.bars.iter().position(|b| *b == id));
        match self.bars.get(at.map_or(0, |i| i + 1)) {
            Some(id) => ctx.memory_mut(|m| m.request_focus(*id)),
            None => self.again = true,
        }
        ctx.request_repaint();
    }

    /// After the page is drawn. egui goes on leading the arrows to a control that was switched off, and the focus is lost there; new
    /// ids for the page make it forget.
    pub fn forget_switched_off(&mut self, ctx: &egui::Context) {
        let (mut on, mut off) = (Vec::new(), false);
        ctx.viewport(|v| {
            for w in v.this_pass.widgets.layers().flat_map(|(_, w)| w.iter()).filter(|w| w.sense.senses_click()) {
                if w.enabled {
                    on.push(w.id);
                } else {
                    off |= self.enabled.contains(&w.id);
                }
            }
        });
        if off {
            self.enabled.clear();
            self.epoch += 1;
            ctx.request_repaint();
        } else {
            self.enabled.extend(on);
        }
    }

    /// With a pad something always has the focus; with a keyboard from the first arrow on. `otherwise`: for a page without controls.
    pub fn keep(&mut self, ctx: &egui::Context, pad: bool, otherwise: Id) {
        let arrow = ctx.input(|i| [Key::ArrowUp, Key::ArrowDown, Key::ArrowLeft, Key::ArrowRight].iter().any(|k| i.key_pressed(*k)));
        let (at, first) = (ctx.memory(|m| m.focused()), widgets::first(ctx).unwrap_or(otherwise));
        if at != self.given {
            self.given = None;
        }
        let late = self.given.is_some_and(|given| given != first);
        if (pad || arrow) && (at.is_none() || self.again || late) {
            self.to_top |= late;
            self.given = (self.again || late).then_some(first);
            ctx.memory_mut(|m| m.request_focus(first));
            ctx.request_repaint();
        }
        self.again = false;
    }
}
