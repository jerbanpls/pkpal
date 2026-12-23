// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The programs of the package's tools folder. Their places are in platform/.

use crate::platform::{Priority, Tool};
use crate::{log, paths, platform};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

/// What the scripts take from outside Python's own library: lz4 opens the game files, capstone names the odd instruction.
const MODULES: [&str; 2] = ["lz4.block", "capstone"];

pub fn python() -> PathBuf {
    paths::tools_dir().join(platform::PYTHON)
}

/// None on macOS.
pub fn zig() -> Option<PathBuf> {
    platform::ZIG.map(|zig| paths::tools_dir().join(zig))
}

/// The script that builds the game.
pub fn build_script() -> PathBuf {
    paths::tools_dir().join("build").join("pkp_build.py")
}

/// The script that finds the shaders in the game files. The macOS package keeps it one folder higher.
pub fn extractor() -> PathBuf {
    let tools = paths::tools_dir();
    Some(tools.join("shaders").join("extract_corpus.py")).filter(|p| p.is_file()).unwrap_or_else(|| tools.join("extract_corpus.py"))
}

/// The shader translator.
pub fn translator() -> PathBuf {
    paths::tools_dir().join(platform::HARNESS)
}

/// What the package should bring and does not: paths below the tools folder, and Python's modules by name. Starts Python once a module.
pub fn missing() -> Vec<String> {
    let tools = paths::tools_dir();
    let runtime = tools.join("build").join("sdk").join(platform::RUNTIME_LIB);
    let wanted = [Some(python()), Some(build_script()), zig(), Some(runtime), Some(extractor()), Some(translator())];
    let gone = wanted.into_iter().flatten().filter(|p| !p.is_file());
    let mut gone: Vec<String> = gone.map(|p| p.strip_prefix(&tools).unwrap_or(&p).display().to_string()).collect();
    if python().is_file() {
        gone.extend(MODULES.iter().filter(|m| !has_module(&python(), m)).map(|m| format!("Python: {m}")));
    }
    gone
}

/// This Python starts and can use the module.
fn has_module(python: &Path, module: &str) -> bool {
    let mut command = Command::new(python);
    command.args(["-I", "-B", "-c", &format!("import {module}")]).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    let ended = Tool::spawn(&mut command, Priority::Normal).and_then(|mut tool| tool.child().wait());
    match &ended {
        Ok(status) if status.success() => return true,
        Ok(status) => log::line("tools", &format!("Python has no {module}: {status}")),
        Err(e) => log::line("tools", &format!("Python does not start: {e}")),
    }
    false
}

/// A Python script of the package, to be given its arguments and started with `platform::Tool::spawn`. Python runs isolated and
/// writes no __pycache__: in the macOS app that would break the signature.
pub fn script(script: &Path) -> Command {
    let mut command = Command::new(python());
    command.arg("-I").arg("-B").arg(script);
    command
}

#[cfg(test)]
#[path = "tools_tests.rs"]
mod tests;
