// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The checks before Set up: disk, memory, write access, Vulkan, a processor with known trouble, the package's tools.

use super::game::{self, Built};
use super::vulkan::{self, Vulkan};
use super::{archive, guard, shaders, tools};
use crate::config::Config;
use crate::files::writecheck;
use crate::platform::this_pc;
use crate::{fsutil, i18n, Result};
use std::path::Path;

const GB: u64 = 1 << 30;
/// The game's build, the shader sources (deleted at the end) and the translated shaders (packed; loose ones take 26 GB).
const BUILD_BYTES: u64 = 6 * GB;
/// The new game program beside the old one, and what the linker writes meanwhile.
const RELINK_BYTES: u64 = GB;
const CORPUS_BYTES: u64 = 5 * GB;
const PACKED_BYTES: u64 = 9 * GB;
const LOOSE_BYTES: u64 = 26 * GB;
const MEMORY_WANTED: u64 = 12 * GB;
/// The first microcode with Intel's fix for 13th and 14th generation desktop processors.
const FIXED_MICROCODE: u32 = 0x12B;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Level {
    Fine,
    /// Set up may start.
    Warning,
    /// Set up must not start.
    Blocked,
}

/// One line of the list. Texts are in the player's language.
#[derive(Clone, Debug, PartialEq)]
pub struct Check {
    pub level: Level,
    pub title: String,
    /// What it means and what to do; empty when fine.
    pub advice: String,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Report {
    pub checks: Vec<Check>,
    /// What Set up still needs on the game's drive.
    pub needed_bytes: u64,
    /// This PC is better off with `gentle_build`.
    pub suggest_gentle: bool,
}

impl Report {
    pub fn blocked(&self) -> bool {
        self.checks.iter().any(|c| c.level == Level::Blocked)
    }

    fn add(&mut self, level: Level, title: &'static str, advice: String) {
        self.checks.push(Check { level, title: i18n::t(title).into(), advice });
    }
}

/// What an unfinished Set up has put on the drive already.
#[derive(Default)]
struct Held {
    corpus: u64,
    shaders: u64,
}

impl Held {
    fn of(game_dir: &Path) -> Held {
        let loose: u64 = archive::loose_files(game_dir).iter().map(|(_, size)| size).sum();
        Held { corpus: fsutil::folder_size(&game_dir.join(shaders::CORPUS)), shaders: fsutil::folder_size(&archive::archive_dir(game_dir)) + loose }
    }
}

/// What Set up still needs: the build is over before the shaders start, so the larger of the two counts.
fn needed(built: bool, shaders_done: bool, loose: bool, held: &Held) -> u64 {
    let build = if built { 0 } else { BUILD_BYTES };
    let packed = if loose { LOOSE_BYTES } else { PACKED_BYTES };
    // a little stays asked for: the sizes are round numbers, and the last blocks need room to work in
    let shaders = if shaders_done { 0 } else { CORPUS_BYTES.saturating_sub(held.corpus) + packed.saturating_sub(held.shaders).max(GB) };
    build.max(shaders)
}

/// The same for a build that may be there and out of date: its translated code went when it was finished, so an outdated one needs the room
/// of a new one. `begun`: what a paused build has written of it.
fn still_needed(built: Built, begun: u64, shaders_done: bool, loose: bool, held: &Held) -> u64 {
    let rest = needed(true, shaders_done, loose, held);
    match built {
        Built::Current => rest,
        Built::Relink => rest.max(RELINK_BYTES),
        Built::Outdated | Built::Never => rest.max(needed(false, shaders_done, loose, held).saturating_sub(begun)).max(GB),
    }
}

/// The 13th and 14th generation for desktops; laptop models carry other letters. "Intel(R) Core(TM) i7-14700KF".
fn affected(brand: &str) -> bool {
    let name = brand.split_whitespace().find_map(|word| word.strip_prefix('i'));
    let Some((tier, name)) = name.filter(|_| brand.contains("Intel")).and_then(|n| n.split_once('-')) else { return false };
    let digits = name.bytes().take_while(u8::is_ascii_digit).count();
    let (model, letters) = name.split_at(digits);
    ["3", "5", "7", "9"].contains(&tier)
        && model.parse().is_ok_and(|m: u32| (13_000..15_000).contains(&m))
        && ["", "K", "KF", "KS", "F", "T"].contains(&letters)
}

/// (shader jobs, build jobs), at most: the guards lower them to what the free memory holds. `gentle`: fewer cores, never more.
pub(super) fn jobs_for(cpus: usize, memory: Option<u64>, gentle: bool) -> (usize, usize) {
    let most = guard::jobs_on(cpus);
    if !gentle {
        return (most, most);
    }
    let by_memory = memory.map_or(usize::MAX, |bytes| (bytes / (2 * GB)) as usize);
    let jobs = (cpus / 2).min(by_memory).clamp(1, 8).min(most);
    (jobs, jobs)
}

/// Takes up to a few seconds (it loads the graphics driver): call it from a `jobs::Loader`.
pub fn run(game_dir: &Path, cfg: &Config) -> Result<Report> {
    let mut report = Report::default();
    // no answer: a finished build is there, and Set up stops with the reason when it asks again
    let built = game::state(game_dir).unwrap_or_else(|e| {
        crate::log::line("checks", &e.log_line());
        Built::Current
    });
    let begun: u64 = ["lift", "obj"].iter().map(|part| fsutil::folder_size(&game_dir.join("build").join(part))).sum();
    let loose = !archive::exists(game_dir) && !archive::loose_files(game_dir).is_empty();
    report.needed_bytes = still_needed(built, begun, shaders::complete(game_dir), loose, &Held::of(game_dir));
    let gigabytes = |bytes: u64| bytes.div_ceil(GB);

    match this_pc::free_space(game_dir) {
        Some(free) if free < report.needed_bytes => {
            let advice = i18n::tf("build.disk_low", &[("needed", &gigabytes(report.needed_bytes)), ("free", &(free / GB))]);
            report.add(Level::Blocked, "build.check_disk", advice);
        }
        Some(_) => report.add(Level::Fine, "build.check_disk", String::new()),
        None => {
            let advice = i18n::tf("build.disk_unknown", &[("needed", &gigabytes(report.needed_bytes))]);
            report.add(Level::Warning, "build.check_disk", advice);
        }
    }
    match writecheck::check(game_dir) {
        Ok(()) => report.add(Level::Fine, "build.check_write", String::new()),
        Err(e) => report.add(Level::Blocked, "build.check_write", e.text()),
    }
    let missing = tools::missing();
    match missing.is_empty() {
        true => report.add(Level::Fine, "build.check_tools", String::new()),
        false => report.add(Level::Blocked, "build.check_tools", i18n::tf("build.tools_missing", &[("what", &missing.join(", "))])),
    }
    if this_pc::DRAWS_WITH_VULKAN {
        let (level, advice) = match vulkan::probe() {
            Vulkan::Gpus(gpus) if gpus.iter().any(|g| !g.software && g.api >= (1, 3)) => (Level::Fine, ""),
            Vulkan::Gpus(gpus) => {
                crate::log::line("checks", &gpus.iter().map(|g| format!("{} {:?}", g.name, g.api)).collect::<Vec<_>>().join(", "));
                (Level::Warning, "build.vulkan_old")
            }
            Vulkan::NoLoader(why) | Vulkan::Failed(why) => {
                crate::log::line("checks", &why);
                (Level::Warning, "build.vulkan_none")
            }
        };
        report.add(level, "build.check_vulkan", if advice.is_empty() { String::new() } else { i18n::t(advice).into() });
    }

    let memory = this_pc::memory().map(|m| m.total);
    match memory.filter(|&m| m < MEMORY_WANTED) {
        Some(small) => {
            report.suggest_gentle = true;
            report.add(Level::Warning, "build.check_memory", i18n::tf("build.memory_low", &[("size", &(small / GB))]));
        }
        None => report.add(Level::Fine, "build.check_memory", String::new()),
    }
    let cpu = this_pc::processor();
    if cpu.brand.as_deref().is_some_and(affected) && cpu.microcode.is_none_or(|m| m < FIXED_MICROCODE) {
        report.suggest_gentle = true;
        report.add(Level::Warning, "build.check_cpu", i18n::t("build.cpu_update").into());
    }
    if cfg.gentle_build {
        report.suggest_gentle = false;
    }
    Ok(report)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn disk_and_jobs() {
        assert_eq!(needed(false, false, false, &Held::default()), 14 * GB);
        assert_eq!(needed(false, true, false, &Held::default()), 6 * GB);
        assert_eq!(needed(true, true, false, &Held::default()), 0);
        // a paused Set up does not ask again for what it has written
        assert_eq!(needed(true, false, false, &Held { corpus: 5 * GB, shaders: 7 * GB }), 2 * GB);
        assert_eq!(needed(true, false, false, &Held { corpus: 6 * GB, shaders: 12 * GB }), GB);
        assert_eq!([1, 2, 3, 4, 5, 8, 16].map(|cpus| jobs_for(cpus, None, false).0), [1, 1, 2, 3, 3, 6, 14]);
        assert!((1..64).all(|cpus| jobs_for(cpus, None, true) <= jobs_for(cpus, None, false)));
        assert_eq!(jobs_for(8, Some(9 * GB), true), (4, 4));
        assert_eq!(jobs_for(1, Some(GB), true), (1, 1));
    }

    #[test]
    fn an_update_of_the_build_needs_room_too() {
        let none = Held::default();
        assert_eq!(still_needed(Built::Current, 0, true, false, &none), 0);
        assert_eq!(still_needed(Built::Outdated, 0, true, false, &none), 6 * GB);
        assert_eq!(still_needed(Built::Relink, 0, true, false, &none), GB);
        // paused: what is written counts, and a little stays asked for
        assert_eq!(still_needed(Built::Outdated, 4 * GB, true, false, &none), 2 * GB);
        assert_eq!(still_needed(Built::Outdated, 9 * GB, true, false, &none), GB);
        // the shaders that are still to come need more than the build
        assert_eq!(still_needed(Built::Outdated, 4 * GB, false, false, &none), 14 * GB);
        assert_eq!(still_needed(Built::Never, 0, false, false, &none), needed(false, false, false, &none));
    }

    #[test]
    fn only_desktop_processors_of_two_generations_are_named() {
        assert!(affected("Intel(R) Core(TM) i7-14700KF") && affected("13th Gen Intel(R) Core(TM) i5-13400"));
        assert!(!affected("Intel(R) Core(TM) i7-13700H") && !affected("AMD Ryzen 7 7700X") && !affected("Intel(R) Core(TM) i9-12900K"));
    }
}
