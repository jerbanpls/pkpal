// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! What the Saves page answers.

use super::*;
use crate::config::Config;
use crate::players::testing::{install, put, KEY};
use crate::ui::Input;

#[test]
fn a_copy_that_was_not_made_says_why() {
    crate::i18n::set_in_this_test("en");
    let dir = install("page-copies");
    let mut cx = Cx::new(&egui::Context::default(), Config::default(), None, Input::Mouse);
    cx.game_dir = dir.to_path_buf();
    let mut said = || {
        SavesPage::default().copy_now(&mut cx);
        cx.notice.take().unwrap().text
    };
    assert_eq!(said(), t("saves.copied"));
    assert_eq!(said(), t("saves.no_change"));
    put(&dir, &format!("save/account/{KEY}/G00/G00.BIN"), "played on");
    assert_eq!(said(), t("saves.copied"));
    list::add(&dir, "Mia").unwrap();
    assert_eq!(said(), t("saves.no_save"));
}
