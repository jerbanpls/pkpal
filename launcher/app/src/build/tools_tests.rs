// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! With a program that stands in for Python.
#![cfg(unix)]

use super::*;
use std::os::unix::fs::PermissionsExt;

#[test]
fn a_python_without_a_module_is_told_from_one_with_it() {
    let dir = crate::fsutil::TestDir::new("tools");
    // knows lz4.block only
    let python = dir.join("python3");
    std::fs::write(&python, "#!/bin/sh\n[ \"$4\" = 'import lz4.block' ]\n").unwrap();
    std::fs::set_permissions(&python, std::fs::Permissions::from_mode(0o755)).unwrap();
    assert!(has_module(&python, "lz4.block"));
    assert!(!has_module(&python, "capstone"));
    assert!(!has_module(&dir.join("none"), "lz4.block"));
}
