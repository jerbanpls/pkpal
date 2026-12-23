// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// No console window on Windows; elsewhere this line means nothing. A command line mode takes the terminal it was started in.
#![windows_subsystem = "windows"]

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    std::process::exit(pkpal_app::run(&args));
}
