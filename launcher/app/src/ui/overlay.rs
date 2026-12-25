// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! What takes a page's place for one answer: a file or folder to choose, a text to type, a yes or no. B and Cancel give no answer.

use super::keyboard::Entry;
use super::picker::Picker;
use super::{widgets, Cx};
use crate::i18n::t;
use eframe::egui;
use std::path::PathBuf;

#[derive(Debug, PartialEq)]
pub enum Answer {
    Path(PathBuf),
    Text(String),
    Yes,
}

pub enum Ask {
    Pick(Picker),
    Type(Entry),
    /// The question and the word on the button that says yes.
    Sure(String, &'static str),
}

pub enum Shown<T> {
    /// Nothing is asked: the page draws itself.
    Page,
    /// The question is on the screen instead of the page.
    Asking,
    Answered(T, Answer),
}

/// `T` says what the page asked for.
pub struct Overlay<T>(Option<(T, Ask)>);

impl<T> Default for Overlay<T> {
    fn default() -> Self {
        Overlay(None)
    }
}

impl<T: Clone> Overlay<T> {
    pub fn pick(&mut self, tag: T, picker: Picker) {
        self.0 = Some((tag, Ask::Pick(picker)));
    }

    pub fn write(&mut self, tag: T, entry: Entry) {
        self.0 = Some((tag, Ask::Type(entry)));
    }

    pub fn sure(&mut self, tag: T, question: String, yes: &'static str) {
        self.0 = Some((tag, Ask::Sure(question, yes)));
    }

    /// B: one step back inside the question, or away with it. False: nothing was asked.
    pub fn back(&mut self) -> bool {
        match &mut self.0 {
            None => false,
            Some((_, ask)) => {
                let went_up = match ask {
                    Ask::Pick(picker) => picker.up(),
                    _ => false,
                };
                if !went_up {
                    self.0 = None;
                }
                true
            }
        }
    }

    pub fn show(&mut self, ui: &mut egui::Ui, cx: &mut Cx) -> Shown<T> {
        let Some((tag, ask)) = &mut self.0 else { return Shown::Page };
        // Some(None): the player said no
        let done: Option<Option<Answer>> = match ask {
            Ask::Pick(picker) => picker.show(ui, cx).map(|p| p.map(Answer::Path)),
            Ask::Type(entry) => entry.show(ui, cx).map(|p| p.map(Answer::Text)),
            Ask::Sure(question, yes) => sure(ui, question, yes),
        };
        match done {
            None => Shown::Asking,
            Some(answer) => {
                let tag = tag.clone();
                self.0 = None;
                cx.ctx.request_repaint();
                let Some(answer) = answer else { return Shown::Asking };
                cx.notice = None; // it was about the last answer; this one gets its own
                Shown::Answered(tag, answer)
            }
        }
    }
}

/// No comes first, so that the pad's focus does not begin on the answer that changes something.
fn sure(ui: &mut egui::Ui, question: &str, yes: &str) -> Option<Option<Answer>> {
    let mut done = None;
    widgets::card(ui, |ui| {
        ui.label(question);
        ui.add_space(8.0);
        ui.horizontal(|ui| {
            if widgets::button(ui, t("ui.cancel")).clicked() {
                done = Some(None);
            }
            if widgets::button(ui, yes).clicked() {
                done = Some(Some(Answer::Yes));
            }
        });
    });
    done
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ui::{keyboard::Keys, Input};

    #[test]
    fn an_answer_takes_the_message_about_the_last_one_away() {
        let ctx = egui::Context::default();
        crate::ui::look::install_fonts(&ctx);
        let mut cx = Cx::new(&ctx, crate::config::Config::default(), None, Input::Mouse);
        let mut overlay = Overlay::default();
        overlay.write((), Entry::new("Password", "good", Keys::Text, 64));
        cx.fail(&crate::Error::new("net.bad_password"));
        let enter = egui::Event::Key { key: egui::Key::Enter, physical_key: None, pressed: true, repeat: false, modifiers: Default::default() };
        let mut answered = None;
        for events in [vec![], vec![enter]] {
            assert!(cx.notice.is_some());
            let _ = ctx.run(egui::RawInput { events, ..Default::default() }, |ctx| {
                egui::CentralPanel::default().show(ctx, |ui| {
                    if let Shown::Answered((), answer) = overlay.show(ui, &mut cx) {
                        answered = Some(answer);
                    }
                });
            });
        }
        assert_eq!(answered, Some(Answer::Text("good".into())));
        assert!(cx.notice.is_none());
    }
}
