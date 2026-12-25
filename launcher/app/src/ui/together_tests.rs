// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! What the Play together page keeps and writes when the player types a password or changes how they play.

use super::*;
use crate::config::Config;
use crate::fsutil::TestDir;
use crate::ui::Input;

const RELAY: &str = "192.0.2.10:47610";

fn page(cx: &mut Cx, dir: &TestDir) -> TogetherPage {
    cx.game_dir = dir.join("");
    let mut page = TogetherPage { role: Role::Relay, internet: true, address: RELAY.into(), ..TogetherPage::default() };
    page.answer(cx, Tag::Password, Answer::Text("secret".into()));
    assert_eq!(linkplay::read(&cx.game_dir).unwrap(), LinkPlay::Internet { relay: RELAY.into(), password: "secret".into() });
    page
}

#[test]
fn a_password_that_cannot_be_used_is_not_kept() {
    let (ctx, dir) = (egui::Context::default(), TestDir::new("together-password"));
    let mut cx = Cx::new(&ctx, Config::default(), None, Input::Mouse);
    let mut page = page(&mut cx, &dir);
    for tag in [Tag::Password, Tag::RelayPassword] {
        cx.notice = None;
        page.answer(&mut cx, tag, Answer::Text("a;b#c".into()));
        assert_eq!(cx.notice.take().unwrap().text, t("net.bad_password"));
    }
    assert_eq!((page.password.as_str(), page.relay_password.as_str()), ("secret", ""));
}

#[test]
fn the_password_of_a_relay_goes_with_the_relay() {
    let (ctx, dir) = (egui::Context::default(), TestDir::new("together-role"));
    let mut cx = Cx::new(&ctx, Config::default(), None, Input::Mouse);
    let mut page = page(&mut cx, &dir);
    page.set_role(&mut cx, Role::Host);
    assert_eq!(linkplay::read(&cx.game_dir).unwrap(), LinkPlay::Internet { relay: NO_RELAY.into(), password: String::new() });
}

#[test]
fn reading_the_page_again_keeps_a_choice_that_waits_for_an_address() {
    let (ctx, dir) = (egui::Context::default(), TestDir::new("together-again"));
    crate::ui::look::install_fonts(&ctx);
    let mut cx = Cx::new(&ctx, Config::default(), None, Input::Mouse);
    cx.game_dir = dir.join("");
    let mut page = TogetherPage::default();
    let look = |page: &mut TogetherPage, cx: &mut Cx| {
        while page.data.as_ref().is_some_and(|d| d.get().is_none()) {
            std::thread::sleep(Duration::from_millis(1));
        }
        let _ = ctx.run(egui::RawInput::default(), |ctx| {
            egui::CentralPanel::default().show(ctx, |ui| page.show(ui, cx));
        });
    };
    page.opened(&mut cx);
    look(&mut page, &mut cx);
    page.internet = true;
    page.set_role(&mut cx, Role::Visit);
    page.load(&mut cx);
    look(&mut page, &mut cx);
    assert!(page.internet && page.role == Role::Visit);
}
