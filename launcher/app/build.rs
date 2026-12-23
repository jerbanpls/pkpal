// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The leaf as the icon of PKPal.exe. Other systems take it from the menu entry or the app folder; there this does nothing.

fn main() {
    println!("cargo:rerun-if-changed=pkpal.rc");
    println!("cargo:rerun-if-changed=assets/icons/leaf.ico");
    embed_resource::compile("pkpal.rc", embed_resource::NONE).manifest_optional().expect("the icon of PKPal.exe");
}
