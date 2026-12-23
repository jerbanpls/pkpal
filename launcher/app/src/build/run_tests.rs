// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Pause and Cancel, through the build script's own code that ends its tools: a tool with a pool of processes, as the lifter is one.
#![cfg(unix)]

use super::*;
use crate::fsutil::TestDir;
use crate::jobs::{Outcome, Stop};
use std::sync::Arc;

/// Prints the numbers of its sixteen processes, then waits for them.
const TOOL: &str = "
import concurrent.futures, os, time
def work(_):
    print('process', os.getpid(), flush=True)
    time.sleep(60)
if __name__ == '__main__':
    print('process', os.getpid(), flush=True)
    with concurrent.futures.ProcessPoolExecutor(16) as pool:
        list(pool.map(work, range(16)))
";

/// What `exclusive` and `lift` of pkp_build.py do around a tool.
const SCRIPT: &str = "
import sys
sys.path.insert(0, sys.argv[1])
import pkp_build
def work(cancel):
    pkp_build.Runner(cancel).run([sys.executable, sys.argv[1] + '/tool.py'], on_line=lambda line: print(line, flush=True))
    return 0
sys.exit(pkp_build.exclusive(sys.argv[1] + '/game', work))
";

#[test]
fn a_stopped_build_ends_at_once_with_every_process_of_its_tools() {
    let dir = TestDir::new("stop");
    let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    // the layout of the package: the lifter beside the script
    std::os::unix::fs::symlink(repo.join("recomp"), dir.join("recomp")).unwrap();
    std::os::unix::fs::symlink(repo.join("game-build/release_b/pkp_build.py"), dir.join("pkp_build.py")).unwrap();
    std::fs::write(dir.join("tool.py"), TOOL).unwrap();
    std::fs::write(dir.join("script.py"), SCRIPT).unwrap();
    let cancel = dir.join("game/build/cancel");
    let (mut processes, mut asked) = (Vec::new(), None);
    let outcome = Job::here("tab.setup", Arc::new(|_| ()), |_| (), |job| {
        let run = Run { job, priority: Priority::Low, stop_file: Some(&cancel), limit: Some(Duration::from_secs(50)) };
        let mut command = Command::new("python3");
        command.args(["-I", "-B"]).arg(dir.join("script.py")).arg(&*dir);
        run.tool(command, |line| {
            processes.extend(line.strip_prefix("process ").and_then(|n| n.parse::<i32>().ok()));
            if processes.len() == 17 && asked.is_none() {
                asked = Some(Instant::now());
                job.stop(Stop::Pause);
            }
            true
        })
        .map(|ended| ended.last)
    });
    let took = asked.expect("the pool did not start").elapsed();
    // SAFETY: signal 0 only asks whether the process is there
    let left = processes.iter().filter(|p| unsafe { libc::kill(**p, 0) } == 0).count();
    assert_eq!((outcome, left), (Outcome::Paused, 0));
    assert!(took < Duration::from_secs(2), "{took:?}");
}
