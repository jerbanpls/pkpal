// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! One game at a time, started by the Play button or by `--play`. The game may outlive the launcher.

use super::{clock, session::Session};
use crate::config::Config;
use crate::jobs::Job;
use crate::build::setup::{self, Stage};
use crate::ini::Ini;
use crate::players::{backup, list};
use crate::{build, i18n, log, paths, platform, Error, Explain, Result};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{self, RecvTimeoutError};
use std::sync::{Arc, Condvar, Mutex, PoisonError};
use std::time::{Duration, Instant, SystemTime};

pub struct Request {
    pub game_dir: PathBuf,
    pub cfg: Config,
    /// An id or a name; None: the active player.
    pub profile: Option<String>,
}

/// How the game ended.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Exit {
    /// None: ended by the system.
    pub code: Option<i32>,
    /// What the game wrote about a crash or a freeze in this session; empty: it ended well.
    pub reports: Vec<PathBuf>,
}

impl Exit {
    pub fn well(&self) -> bool {
        self.code == Some(0) && self.reports.is_empty()
    }

    /// For the player.
    pub fn text(&self) -> String {
        i18n::t(if self.well() { "play.ended" } else { "play.crashed" }).into()
    }
}

/// The running game. Clones are the same one; dropping it leaves the game alone.
#[derive(Clone, Default)]
pub struct Running(Arc<(Mutex<Option<Exit>>, Condvar)>);

impl Running {
    /// None while it runs.
    pub fn exit(&self) -> Option<Exit> {
        self.0 .0.lock().unwrap_or_else(PoisonError::into_inner).clone()
    }

    pub fn wait(&self) -> Exit {
        let (exit, ended) = &*self.0;
        let running = exit.lock().unwrap_or_else(PoisonError::into_inner);
        ended.wait_while(running, |e| e.is_none()).unwrap_or_else(PoisonError::into_inner).clone().unwrap_or_default()
    }

    /// For the thread that waits for the game.
    pub fn end(&self, how: Exit) {
        *self.0 .0.lock().unwrap_or_else(PoisonError::into_inner) = Some(how);
        self.0 .1.notify_all();
    }
}

/// What the game writes about its own end.
const REPORTS: [&str; 4] = ["pkp_crash.txt", "pkp_freeze.txt", "pkp_fatal.txt", "libpkp_rt_freeze.txt"];
const LOG: &str = "pkp.log";
/// The game's error output of the last start. A game that the system cannot even load has no log yet: the reason is only here.
const OUTPUT: &str = "pkp_stderr.txt";

static STARTED: AtomicBool = AtomicBool::new(false);

/// The one game of this launcher; free again when it goes.
struct Turn;

impl Turn {
    fn take() -> Result<Turn> {
        if platform::game_running() || STARTED.swap(true, Ordering::SeqCst) {
            return Err(Error::new("play.running"));
        }
        Ok(Turn)
    }
}

impl Drop for Turn {
    fn drop(&mut self) {
        STARTED.store(false, Ordering::SeqCst);
    }
}

/// Starts the game for a player: refuses while one runs or Set up is not done (each with its own text), writes `[fs] save_dir` and the
/// player's ids into pkp.ini, then starts it. Needs no internet. Looking whether all is ready takes seconds on a small PC: `go_on` is
/// asked after it, and its error ends the start. `on_end` is called on another thread after `Running::end`.
pub fn start(request: &Request, go_on: &dyn Fn() -> Result<()>, on_end: Box<dyn FnOnce() + Send>) -> Result<Running> {
    let turn = Turn::take()?;
    match setup::stage(&request.game_dir, &request.cfg)? {
        Stage::Ready | Stage::Playable => {}
        Stage::NoFiles | Stage::Fresh => return Err(Error::new("play.not_set_up")),
        Stage::Unfinished => return Err(Error::new("play.unfinished")),
        Stage::Update { .. } => return Err(Error::new("play.needs_update")),
    }
    go_on()?;
    launch(request, &paths::game_exe(&request.game_dir), turn, on_end)
}

/// The player and the save folder into pkp.ini. Nothing is written that is there already.
fn prepare(request: &Request) -> Result<()> {
    let dir = &request.game_dir;
    match &request.profile {
        Some(wanted) => {
            list::select(dir, wanted)?;
        }
        None => list::apply_active(dir)?,
    }
    let path = dir.join(paths::PKP_INI);
    let set = std::fs::read(&path).ok().and_then(|b| Ini::parse(&String::from_utf8_lossy(&b)).get("fs", "save_dir"));
    if set.is_none_or(|v| v.trim().is_empty()) {
        // left empty, the game keeps its saves elsewhere and the player sees an empty game
        std::fs::create_dir_all(dir.join("save")).or_error("play.start_failed")?;
        let mut ini = Ini::read(&path)?;
        ini.set("fs", "save_dir", "save");
        ini.write(&path)?;
    }
    Ok(())
}

fn command(request: &Request, exe: &Path) -> Command {
    let dir = &request.game_dir;
    let mut command = Command::new(exe);
    // a file, not a pipe: the game may outlive the launcher
    let output = std::fs::File::create(dir.join(OUTPUT)).map_or_else(|_| Stdio::null(), Stdio::from);
    command.current_dir(dir).args(["--log", LOG]).stdin(Stdio::null()).stdout(Stdio::null()).stderr(output);
    let pkp = std::fs::read(dir.join(paths::PKP_INI)).map(|b| Ini::parse(&String::from_utf8_lossy(&b))).unwrap_or_else(|_| Ini::empty());
    if dir.join(paths::PKP_INI).is_file() {
        command.args(["--ini", paths::PKP_INI]);
    }
    // nothing goes online by itself: a server named in pkp.ini counts only while the switch is on
    if let Some(server) = pkp.get("net", "cloud_server") {
        command.env("NXRT_NET_CLOUD_SERVER", if request.cfg.cloud_islands { server.trim() } else { "" });
    }
    clock::apply(&pkp, &mut command);
    // Mesa's shader cache of 1 GB is too small for the game; a size the player set counts
    if std::env::var_os("MESA_SHADER_CACHE_MAX_SIZE").is_none() {
        command.env("MESA_SHADER_CACHE_MAX_SIZE", "4G");
    }
    let translator = crate::build::tools::translator();
    if translator.is_file() {
        command.env("NXRT_NVN_TRANSLATOR", translator);
    }
    command
}

/// Copies of the save while the game runs, every so many minutes as pkp.ini says at that moment.
fn copy_while_playing(game_dir: &Path, ended: &mpsc::Receiver<()>, tick: Duration, minute: Duration) {
    let mut last = Instant::now();
    while let Err(RecvTimeoutError::Timeout) = ended.recv_timeout(tick) {
        let every = backup::plan(game_dir).map_or(0, |p| p.every);
        if every == 0 {
            last = Instant::now(); // the clock starts when it is switched on
        } else if last.elapsed() >= minute * every {
            last = Instant::now();
            if let Err(e) = backup::make(game_dir, backup::Kind::Timed) {
                log::line("play", &e.log_line());
            }
        }
    }
}

fn reports(game_dir: &Path, since: SystemTime) -> Vec<PathBuf> {
    let fresh = |p: &PathBuf| std::fs::metadata(p).and_then(|m| m.modified()).is_ok_and(|m| m + Duration::from_secs(2) >= since);
    REPORTS.iter().map(|n| game_dir.join(n)).filter(fresh).collect()
}

fn follow(mut child: Child, game_dir: &Path, started: SystemTime, session: Option<Session>) -> Exit {
    let (stop, ended) = mpsc::channel::<()>();
    let dir = game_dir.to_path_buf();
    let copies = std::thread::spawn(move || copy_while_playing(&dir, &ended, Duration::from_secs(5), Duration::from_secs(60)));
    let status = child.wait();
    drop(stop);
    let _ = copies.join();
    let code = status.map_err(|e| log::line("play", &format!("lost track of the game: {e}"))).ok().and_then(|s| s.code());
    let exit = Exit { code, reports: reports(game_dir, started) };
    log::line("play", &format!("the game ended: {:?}, {} report(s)", exit.code, exit.reports.len()));
    if let Some(session) = session {
        if let Err(e) = session.finish(game_dir, exit.well()) {
            log::line("play", &e.log_line());
        }
    }
    exit
}

fn launch(request: &Request, exe: &Path, turn: Turn, on_end: Box<dyn FnOnce() + Send>) -> Result<Running> {
    prepare(request)?;
    build::beside::refresh(&request.game_dir)?;
    let mut command = command(request, exe);
    // without it only the game's Players tab is missing
    let session = Session::start(&request.game_dir, &mut command).map_err(|e| log::line("play", &e.log_line())).ok();
    let started = SystemTime::now();
    let child = command.spawn().or_error("play.start_failed")?;
    let running = Running::default();
    let (game, dir) = (running.clone(), request.game_dir.clone());
    std::thread::spawn(move || {
        let exit = follow(child, &dir, started, session);
        drop(turn);
        game.end(exit);
        on_end();
    });
    Ok(running)
}

/// After the game: a copy of the save, if wanted (players/backup.rs), and the new shaders (build/shaders.rs). Returns the sentence for
/// the end; empty: nothing to say.
pub fn after(job: &Job, game_dir: &Path, exit: &Exit) -> Result<String> {
    let mut said = Vec::new();
    let copy = backup::plan(game_dir).and_then(|p| if p.after_play { backup::make(game_dir, backup::Kind::AfterPlay) } else { Ok(None) });
    match copy {
        Ok(Some(_)) => said.push(i18n::t("play.backup_made").to_string()),
        Ok(None) => {}
        Err(e) => {
            log::line("play", &e.log_line());
            said.push(e.text());
        }
    }
    log::line("play", &format!("after the game, code {:?}", exit.code));
    let shaders = build::shaders::add_missing(job, game_dir)?;
    if shaders > 0 {
        said.push(i18n::tf("play.shaders", &[("count", &shaders)]));
    }
    Ok(said.join(" "))
}

#[cfg(test)]
#[path = "start_tests.rs"]
mod tests;
