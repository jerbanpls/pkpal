// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (GPL-3.0-or-later): the checksum list and the download that is checked before it counts.
//! New versions, from PKPal's public list of releases. `check` is called by the button, and at the start only when the player switched
//! `Config::update_check` on. Never when `paths::managed()`. The request says who asks (PKPal and its version) and nothing else.

use super::update_apply;
use crate::jobs::Job;
use crate::{i18n, paths, platform, Error, Explain, Result};
use sha2::{Digest, Sha256};
use std::fs;
use std::io::{Read, Write};
use std::path::Path;
use std::time::Duration;

const RELEASES: &str = "https://api.github.com/repos/jerbanpls/pkpal/releases?per_page=30";
/// Files are only taken from the project's own releases.
const FILES: &str = "https://github.com/jerbanpls/pkpal/releases/download/";
const SUMS: &str = "SHA256SUMS.txt";

#[derive(Clone, Debug, PartialEq)]
pub struct Release {
    /// "1.0.1"
    pub version: String,
    /// The release's page, for "What is new".
    pub page: String,
    /// The package for this system.
    pub file: String,
    pub url: String,
    pub bytes: u64,
    /// From the release's SHA256SUMS.txt.
    pub sha256: String,
}

/// None: this is the newest version. Uses the internet.
pub fn check() -> Result<Option<Release>> {
    if paths::managed() {
        return Ok(None);
    }
    let list = text_at(RELEASES)?;
    let Some((mut release, sums)) = pick(&list, env!("CARGO_PKG_VERSION"), &platform::package_suffix())? else { return Ok(None) };
    release.sha256 = sum_for(&text_at(&sums)?, &release.file).ok_or_else(|| Error::new("care.update.check_failed").detail("no checksum"))?;
    Ok(Some(release))
}

/// Downloads, compares the checksum and puts the new files in place; the old ones come back when a step fails. The game folder's own
/// files stay. The new version counts from the next start, which the caller offers.
pub fn install(job: &Job, release: &Release) -> Result<()> {
    if paths::managed() || !platform::CAN_REPLACE_ITSELF {
        return Err(Error::new("care.update.by_hand"));
    }
    if platform::game_running() {
        return Err(Error::new("care.game_running"));
    }
    if !release.url.starts_with(FILES) || release.file.contains(['/', '\\']) {
        return Err(Error::new("care.update.damaged").detail(&release.url));
    }
    let program = paths::program();
    let folder = paths::program_dir();
    let name = program.file_name().ok_or_else(|| Error::new("care.update.failed").detail("no program name"))?;
    let work = update_apply::begin(&folder)?;
    let done = (|| {
        job.phase(i18n::t("care.update.download"), 0.0..0.6);
        let package = work.join(&release.file);
        let answer = agent().get(&release.url).call().or_error("care.update.check_failed")?;
        download(job, &mut answer.into_reader(), &package, release)?;
        job.phase(i18n::t("care.update.unpack"), 0.6..0.7);
        let staged = update_apply::unpack(job, &package, &work)?;
        // the package has about 20,000 small files: on a slow Windows computer this takes minutes
        job.phase(i18n::t("care.update.install"), 0.7..1.0);
        job.check()?;
        update_apply::swap(&folder, &staged, &work, name, &|from, to| fs::rename(from, to), &|n, all| job.progress(n as u64, all as u64, ""))
    })();
    update_apply::end(&folder);
    done
}

/// At the launcher's start, before anything else uses its files. What fails is only logged: the launcher is what repairs the rest.
pub fn finish_interrupted() {
    let program = paths::program();
    if let Some(name) = program.file_name().filter(|_| !paths::managed() && platform::CAN_REPLACE_ITSELF) {
        if let Err(e) = update_apply::recover(&paths::program_dir(), name) {
            crate::log::line("update", &e.log_line());
        }
    }
}

fn agent() -> ureq::Agent {
    ureq::AgentBuilder::new()
        .timeout_connect(Duration::from_secs(20))
        .timeout_read(Duration::from_secs(60))
        .redirects(5)
        .user_agent(&format!("PKPal/{}", env!("CARGO_PKG_VERSION")))
        .build()
}

fn text_at(url: &str) -> Result<String> {
    agent().get(url).call().or_error("care.update.check_failed")?.into_string().or_error("care.update.check_failed")
}

/// Into `file`, which is only good when the size and the checksum are the published ones.
fn download(job: &Job, from: &mut dyn Read, file: &Path, release: &Release) -> Result<()> {
    let mut to = fs::File::create(file).or_error("care.update.failed")?;
    let (mut hash, mut done, mut buf) = (Sha256::new(), 0u64, vec![0u8; 1 << 16]);
    let mut from = from.take(release.bytes.saturating_add(1)); // one more shows a file that is too large
    loop {
        job.check()?;
        let n = from.read(&mut buf).or_error("care.update.check_failed")?;
        if n == 0 {
            break;
        }
        hash.update(&buf[..n]);
        to.write_all(&buf[..n]).or_error("care.update.failed")?;
        done += n as u64;
        job.progress(done, release.bytes, &release.file);
    }
    let sum: String = hash.finalize().iter().map(|b| format!("{b:02x}")).collect();
    if done != release.bytes || !sum.eq_ignore_ascii_case(&release.sha256) {
        return Err(Error::new("care.update.damaged").detail(format!("{done} bytes, {sum}")));
    }
    to.sync_all().or_error("care.update.failed")
}

/// The line of `file` in a SHA256SUMS.txt.
fn sum_for(sums: &str, file: &str) -> Option<String> {
    sums.trim_start_matches('\u{feff}').lines().find_map(|line| {
        let (sum, name) = line.trim().split_once(char::is_whitespace)?;
        (name.trim_start().trim_start_matches('*') == file && sum.len() == 64).then(|| sum.to_ascii_lowercase())
    })
}

/// A version as something to compare: the numbers, then the part after `-` (none is the newest), its number compared as a number.
type Order = (Vec<u32>, bool, String, u32);

fn order(version: &str) -> Option<Order> {
    let version = version.trim().trim_start_matches('v');
    let (numbers, pre) = version.split_once('-').map_or((version, ""), |(n, p)| (n, p));
    let numbers = numbers.split('.').map(|n| n.parse().ok()).collect::<Option<Vec<u32>>>()?;
    let word = pre.trim_end_matches(|c: char| c.is_ascii_digit());
    let count = pre[word.len()..].parse().unwrap_or(0);
    Some((numbers, pre.is_empty(), word.trim_end_matches('.').to_string(), count))
}

/// The newest release above `current` that has this system's package, and where its checksums are. A pre-release is offered only to
/// somebody who runs one.
fn pick(list: &str, current: &str, suffix: &str) -> Result<Option<(Release, String)>> {
    let list: Vec<serde_json::Value> = serde_json::from_str(list).or_error("care.update.check_failed")?;
    let now = order(current).ok_or_else(|| Error::new("care.update.check_failed").detail(current))?;
    let mut best: Option<(Order, Release, String)> = None;
    for release in &list {
        let text = |v: &serde_json::Value, key: &str| v[key].as_str().unwrap_or_default().to_string();
        let version = text(release, "tag_name").trim_start_matches('v').to_string();
        let Some(at) = order(&version) else { continue };
        let early = release["prerelease"].as_bool().unwrap_or(false) || !at.1;
        if release["draft"].as_bool().unwrap_or(false) || (early && now.1) || at <= now || best.as_ref().is_some_and(|(b, ..)| at <= *b) {
            continue;
        }
        let assets = release["assets"].as_array().map(Vec::as_slice).unwrap_or_default();
        let asset = |name: &str| assets.iter().find(|a| text(a, "name") == name);
        let file = format!("PKPal-{version}{suffix}");
        let (Some(package), Some(sums)) = (asset(&file), asset(SUMS)) else { continue };
        let found = Release {
            version,
            page: text(release, "html_url"),
            file,
            url: text(package, "browser_download_url"),
            bytes: package["size"].as_u64().unwrap_or(0),
            sha256: String::new(),
        };
        best = Some((at, found, text(sums, "browser_download_url")));
    }
    Ok(best.map(|(_, release, sums)| (release, sums)))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::jobs::Outcome;
    use std::sync::Arc;

    fn list(releases: &[(&str, bool, bool)]) -> String {
        let all: Vec<_> = releases.iter().map(|(tag, pre, draft)| {
            let version = tag.trim_start_matches('v');
            serde_json::json!({ "tag_name": tag, "prerelease": pre, "draft": draft, "html_url": "page", "assets": [
                { "name": format!("PKPal-{version}-x.zip"), "size": 3, "browser_download_url": "u" },
                { "name": SUMS, "size": 1, "browser_download_url": "s" }]})
        }).collect();
        serde_json::to_string(&all).unwrap()
    }

    #[test]
    fn the_newest_release_above_ours_is_offered() {
        let all = list(&[("v1.0.0-pre2", true, false), ("v1.0.0-pre10", true, false), ("v1.0.0", false, false), ("v2.0.0", false, true)]);
        let version = |current: &str, list: &str| pick(list, current, "-x.zip").unwrap().map(|(r, _)| r.version);
        assert_eq!(version("1.0.0-pre1", &all).as_deref(), Some("1.0.0"));
        assert_eq!(version("1.0.0-pre1", &list(&[("v1.0.0-pre2", true, false), ("v1.0.0-pre10", true, false)])).as_deref(), Some("1.0.0-pre10"));
        assert_eq!(version("1.0.0", &all), None);
        assert_eq!(version("0.9.0", &list(&[("v1.0.0-pre2", true, false)])), None);
        assert_eq!(pick(&all, "1.0.0-pre1", "-other").unwrap(), None);
        assert!(pick("{}", "1.0.0", "-x.zip").is_err());
    }

    #[test]
    fn a_download_counts_only_with_the_published_size_and_checksum() {
        let abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        assert_eq!(sum_for(&format!("{abc} *a.zip\n{abc}  b\n"), "a.zip").as_deref(), Some(abc));
        assert_eq!(sum_for(&format!("{abc}  b.zip\n"), "a.zip"), None);
        let dir = crate::fsutil::TestDir::new("download");
        let get = |data: &[u8]| {
            let release = Release { version: String::new(), page: String::new(), file: "f".into(), url: String::new(), bytes: 3, sha256: abc.into() };
            Job::here("tab.settings", Arc::new(|_| ()), |_| (), |job| {
                download(job, &mut &data[..], &dir.join("f"), &release)?;
                Ok(String::new())
            })
        };
        assert!(matches!(get(b"abc"), Outcome::Done(_)));
        for bad in [&b"abd"[..], b"ab", b"abcd"] {
            assert!(matches!(get(bad), Outcome::Failed(e) if e.key == "care.update.damaged"));
        }
    }
}
