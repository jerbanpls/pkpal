// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Set up from beginning to end, and what is left of it. Used by the Set up page and by `--set-up`.

use super::checks::{self, Level};
use super::game::{self, Built};
use super::translate::{self, Part};
use super::{prepare, shaders, vulkan, warmup};
use crate::config::{self, Config};
use crate::files::{dump, scan, unpack};
use crate::jobs::Job;
use crate::platform::{self, this_pc, Priority};
use crate::players::quality;
use crate::players::settings::{self, File, Key};
use crate::{i18n, paths, Error, Result};
use std::ops::Range;
use std::path::{Path, PathBuf};

pub struct Request {
    pub game_dir: PathBuf,
    /// The package or folder the player chose. None: the files chosen before (`Config::dump_dir`).
    pub source: Option<PathBuf>,
    /// An add-on as a file of its own.
    pub add_on: Option<PathBuf>,
    pub cfg: Config,
    /// Stop as soon as the game can be played; `rest` does what is left.
    pub early: bool,
}

/// How far the game in a folder is.
#[derive(Clone, Debug, PartialEq)]
pub enum Stage {
    /// No game files chosen yet, or they are gone.
    NoFiles,
    /// Files chosen, nothing built.
    Fresh,
    /// Begun and paused: Set up goes on from there.
    Unfinished,
    /// A new launcher version: "Finish update". `long`: the game's code is built again (up to an hour), else it is a relink (a minute).
    Update { long: bool },
    /// Some shaders are still to be translated: the game can be played, and waits a moment for one it lacks.
    Playable,
    Ready,
}

/// Quick enough for the start of the window, but it runs `pkp_build.py --check`: use a `jobs::Loader`.
pub fn stage(game_dir: &Path, cfg: &Config) -> Result<Stage> {
    if cfg.dump_dir.is_empty() || dump::scan(&cfg.dump_dir).chosen.is_none() {
        return Ok(Stage::NoFiles);
    }
    Ok(stage_of(game::state(game_dir)?, game_dir.join("build").is_dir(), Shaders::of(game_dir)))
}

#[derive(Clone, Copy)]
enum Shaders {
    TooFew,
    Enough,
    All,
}

impl Shaders {
    fn of(game_dir: &Path) -> Shaders {
        if shaders::complete(game_dir) {
            Shaders::All
        } else if shaders::playable(game_dir) {
            Shaders::Enough
        } else {
            Shaders::TooFew
        }
    }
}

/// The hidden first run is no condition for playing: it may fail, or meet no shader that is missing, and either way leaves nothing behind.
fn stage_of(built: Built, begun: bool, shaders: Shaders) -> Stage {
    match built {
        Built::Never if begun => Stage::Unfinished,
        Built::Never => Stage::Fresh,
        Built::Outdated => Stage::Update { long: true },
        Built::Relink => Stage::Update { long: false },
        Built::Current => match shaders {
            Shaders::All => Stage::Ready,
            Shaders::Enough => Stage::Playable,
            Shaders::TooFew => Stage::Unfinished,
        },
    }
}

/// Checks, unpacking, the game's build, shaders, the hidden first run. Finished steps are passed over, so Pause and a later start are
/// the same as never having stopped. Saves `Config::dump_dir` with `config::update` when a new source was unpacked. Never touches
/// saves. Returns the sentence for the end.
pub fn run(job: &Job, request: &Request) -> Result<String> {
    let game_dir = &request.game_dir;
    if platform::game_running() {
        return Err(Error::new("build.game_running"));
    }
    let chosen_before = || (!request.cfg.dump_dir.is_empty()).then(|| PathBuf::from(&request.cfg.dump_dir));
    let source = request.source.clone().or_else(chosen_before).ok_or_else(|| Error::new("files.none"))?;
    job.phase(i18n::t("build.step_check"), 0.0..0.02);
    // the files first: what is wrong with them is what the player should hear, and looking changes nothing
    let found = scan::check(&source)?;
    job.log(&format!("game files: {:?} {} {} bytes, add-ons {:?}", found.kind, found.version, found.bytes, found.add_ons));
    let report = checks::run(game_dir, &request.cfg)?;
    for check in &report.checks {
        job.log(&format!("check {:?}: {} {}", check.level, check.title, check.advice));
    }
    if let Some(stop) = report.checks.iter().find(|c| c.level == Level::Blocked) {
        return Err(Error::new("build.blocked").with("what", &stop.title).with("why", &stop.advice));
    }
    job.check()?;
    job.phase(i18n::t("build.step_unpack"), 0.02..0.2);
    let folder = unpack::import(job, game_dir, &source)?;
    if request.source.is_some() {
        keep_choice(&request.cfg, &folder)?;
    }
    if let Some(add_on) = &request.add_on {
        unpack::import_add_on(job, game_dir, add_on)?;
    }
    let files = Files::of(&folder.to_string_lossy())?;
    let Effort { priority, shader_jobs, build_jobs } = Effort::of(&request.cfg);
    let gentle = request.cfg.gentle_build;
    if game::state(game_dir)? != Built::Current {
        let had_build = game_dir.join("build").exists();
        let built = game::build(job, game_dir, &files.exefs, build_jobs, gentle, 0.2..0.6);
        if built.is_err() && job.cancelling() && !had_build {
            let _ = std::fs::remove_dir_all(game_dir.join("build"));
        }
        built?;
    }
    write_paths(game_dir, request.source.is_some(), &files.exefs, &files.romfs, files.romfs_base.as_deref(), &files.aoc_dir)?;
    // Play asks the same: a build it would refuse is Set up's failure, not a finished Set up that comes back
    let built = game::state(game_dir)?;
    if built != Built::Current {
        return Err(Error::new("build.game_failed").detail(format!("built, but {built:?} for Play")));
    }
    let part = if request.early { Part::First } else { Part::Whole };
    files.shaders(job, game_dir, shader_jobs, priority, part, 0.6..0.93)?;
    let first = !game_dir.join(paths::CONTROLS_INI).is_file();
    warmup::run(job, game_dir, 0.93..0.96)?;
    if first {
        begin_quality(job, game_dir);
    }
    prepare::run(job, game_dir, shader_jobs, priority, 0.96..1.0)?;
    Ok(i18n::t(if shaders::complete(game_dir) { "build.done" } else { "build.playable" }).into())
}

/// The picture a new install begins with. The hidden first run has written the game's settings; without it they stay the console's.
fn begin_quality(job: &Job, game_dir: &Path) {
    if !game_dir.join(paths::CONTROLS_INI).is_file() || !this_pc::DRAWS_WITH_VULKAN || !vulkan::only_built_in() {
        return;
    }
    match quality::start_as_laptop(game_dir) {
        Ok(()) => job.log("built-in graphics only: the picture starts with the Laptop preset"),
        Err(e) => job.log(&e.log_line()),
    }
}

/// The shaders that an early end of `run` left out. Pauses when the game starts. Returns the sentence for the end.
pub fn rest(job: &Job, game_dir: &Path, cfg: &Config) -> Result<String> {
    if platform::game_running() {
        return Err(Error::new("build.game_running"));
    }
    let Effort { priority, shader_jobs, .. } = Effort::of(cfg);
    Files::of(&cfg.dump_dir)?.shaders(job, game_dir, shader_jobs, priority, Part::Rest, 0.0..1.0)?;
    Ok(i18n::t("build.rest_done").into())
}

/// The game files in the folder the player chose.
struct Files {
    exefs: PathBuf,
    romfs: PathBuf,
    romfs_base: Option<PathBuf>,
    aoc_dir: String,
}

impl Files {
    fn of(folder: &str) -> Result<Files> {
        let scanned = dump::scan(folder);
        let chosen = scanned.chosen.ok_or_else(|| Error::new(scanned.problem).detail(scanned.errors.join(" ")))?;
        let romfs_base = (!chosen.romfs_base.is_empty()).then(|| PathBuf::from(&chosen.romfs_base));
        Ok(Files { exefs: chosen.exefs.into(), romfs: chosen.romfs.into(), romfs_base, aoc_dir: scanned.aoc_dir })
    }

    fn shaders(&self, job: &Job, game_dir: &Path, jobs: usize, priority: Priority, part: Part, share: Range<f32>) -> Result<()> {
        let main = self.exefs.join("main");
        let build = dump::main_build_id(&main).unwrap_or_default();
        let source = translate::Source { romfs: &self.romfs, romfs_base: self.romfs_base.as_deref(), main: &main, build };
        translate::cache(job, game_dir, &source, jobs, priority, part, share)
    }
}

/// What Set up takes of this PC.
struct Effort {
    priority: Priority,
    shader_jobs: usize,
    build_jobs: usize,
}

impl Effort {
    fn of(cfg: &Config) -> Effort {
        let priority = if cfg.gentle_build { Priority::Idle } else { Priority::Low };
        let (shader_jobs, build_jobs) = checks::jobs_for(shaders::cpus(), platform::this_pc::memory().map(|m| m.total), cfg.gentle_build);
        Effort { priority, shader_jobs, build_jobs }
    }
}

fn keep_choice(cfg: &Config, folder: &Path) -> Result<()> {
    let file = paths::config_file().ok_or_else(|| Error::new("error.no_home"))?;
    let folder = folder.to_string_lossy().into_owned();
    config::update(&file, cfg, |c| c.dump_dir = folder).1
}

/// A path inside the game folder is written relative to it, so that the folder can be moved.
fn portable(game_dir: &Path, path: &Path) -> String {
    let real = |p: &Path| std::fs::canonicalize(p).unwrap_or_else(|_| p.to_path_buf());
    let inside = real(path).strip_prefix(real(game_dir)).map(Path::to_path_buf).ok().filter(|p| !p.as_os_str().is_empty());
    inside.unwrap_or_else(|| path.to_path_buf()).to_string_lossy().replace('\\', "/")
}

/// Points pkp.ini at the game files and the shader cache. `new_files`: the player just chose them; else a value that names something
/// that is there stays, as long as it is the game version that was built: a folder that got a newer update has both.
fn write_paths(game_dir: &Path, new_files: bool, exefs: &Path, romfs: &Path, base: Option<&Path>, aoc: &str) -> Result<()> {
    let key = |section, name| Key(File::Game, section, name);
    let version = |exefs: &Path| dump::main_build_id(&exefs.join("main"));
    let played = settings::get(game_dir, key("fs", "exefs"))?.filter(|v| !v.trim().is_empty());
    let new_files = new_files || played.is_some_and(|v| version(&game_dir.join(v.trim())) != version(exefs));
    let mut values: Vec<(Key, Option<String>)> = Vec::new();
    for (name, path) in [("exefs", exefs), ("romfs", romfs)] {
        let kept = settings::get(game_dir, key("fs", name))?.filter(|v| !v.trim().is_empty() && game_dir.join(v.trim()).exists());
        if new_files || kept.is_none() {
            values.push((key("fs", name), Some(portable(game_dir, path))));
        }
    }
    if values.iter().any(|(k, _)| k.2 == "romfs") {
        values.push((key("fs", "romfs_base"), base.map(|b| portable(game_dir, b))));
    }
    values.push((key("nvn", "shader_cache"), Some(shaders::SPIRV.into())));
    if settings::get(game_dir, key("nvn", "dump_missing"))?.is_none() {
        values.push((key("nvn", "dump_missing"), Some(shaders::MISSING.into())));
    }
    if !aoc.is_empty() && (new_files || settings::get(game_dir, key("fs", "aoc_dir"))?.is_none()) {
        values.push((key("fs", "aoc_dir"), Some(portable(game_dir, Path::new(aoc)))));
    }
    let values: Vec<(Key, Option<&str>)> = values.iter().map(|(k, v)| (*k, v.as_deref())).collect();
    settings::set(game_dir, &values)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_built_game_with_its_shaders_can_be_played() {
        assert_eq!(stage_of(Built::Current, true, Shaders::All), Stage::Ready);
        assert_eq!(stage_of(Built::Current, true, Shaders::Enough), Stage::Playable);
        assert_eq!(stage_of(Built::Current, true, Shaders::TooFew), Stage::Unfinished);
        assert_eq!(stage_of(Built::Never, true, Shaders::TooFew), Stage::Unfinished);
        assert_eq!(stage_of(Built::Never, false, Shaders::TooFew), Stage::Fresh);
        assert_eq!(stage_of(Built::Relink, true, Shaders::Enough), Stage::Update { long: false });
    }

    #[test]
    fn the_game_is_played_from_the_version_that_was_built() {
        let dir = crate::fsutil::TestDir::new("setup-paths");
        let files = |name: &str, version: u8| {
            let (exefs, romfs) = (dir.join(name).join("exefs"), dir.join(name).join("romfs"));
            std::fs::create_dir_all(&romfs).unwrap();
            let mut main = vec![version; 0x60];
            main[..4].copy_from_slice(b"NSO0");
            crate::fsutil::write_atomic(&exefs.join("main"), &main).unwrap();
            (exefs, romfs)
        };
        let set = |(exefs, romfs): &(PathBuf, PathBuf)| write_paths(&dir, false, exefs, romfs, None, "").unwrap();
        let played = || settings::get(&dir, Key(File::Game, "fs", "exefs")).unwrap().unwrap();
        let (old, new, copy) = (files("old", 1), files("new", 2), files("copy", 2));
        set(&old);
        assert_eq!(played(), "old/exefs");
        set(&new);
        assert_eq!(played(), "new/exefs");
        set(&copy); // the same version: the player's own path stays
        assert_eq!(played(), "new/exefs");
        assert_eq!(settings::get(&dir, Key(File::Game, "fs", "romfs")).unwrap().unwrap(), "new/romfs");
    }
}
