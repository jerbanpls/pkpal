// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (events.rs, GPL-3.0-or-later), reduced by PKPal.
//! A timed event an earlier build's player chose (`[time] event_preset`): the clock the game gets is worked out at every start.
//! Without it the save would see time jump back. This launcher has no row to choose one.

use crate::ini::Ini;
use chrono::{DateTime, Local, TimeZone};
use std::process::Command;

const LIMIT_MINUTES: i64 = 10 * 366 * 24 * 60;
/// (name, year, month, day), 09:00 local time.
const EVENTS: [(&str, i32, u32, u32); 4] =
    [("copycat", 2026, 4, 1), ("hoppip", 2026, 3, 12), ("bulbasaur", 2026, 4, 21), ("sableye", 2026, 5, 1)];

/// Minutes to add to the clock. None: no event chosen, or a name nobody knows.
pub(super) fn offset(pkp: &Ini, now: &DateTime<Local>) -> Option<i64> {
    let id = pkp.get("time", "event_preset")?.trim().to_ascii_lowercase();
    let &(_, year, month, day) = EVENTS.iter().find(|e| e.0 == id)?;
    let target = Local.with_ymd_and_hms(year, month, day, 9, 0, 0).single()?;
    let seconds = target.timestamp() - now.timestamp();
    Some((seconds.div_euclid(60) + i64::from(seconds.rem_euclid(60) >= 30)).clamp(-LIMIT_MINUTES, LIMIT_MINUTES))
}

pub(super) fn apply(pkp: &Ini, command: &mut Command) {
    if let Some(minutes) = offset(pkp, &Local::now()) {
        command.env("NXRT_TIME_CLOCK_OFFSET", minutes.to_string()).env("NXRT_TIME_CLOCK_SCOPE", "all");
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_a_known_event_moves_the_clock() {
        let now = Local.with_ymd_and_hms(2026, 4, 1, 8, 0, 0).unwrap();
        let of = |text: &str| offset(&Ini::parse(text), &now);
        assert_eq!(of("[time]\nevent_preset = Copycat\n"), Some(60));
        assert_eq!(of("[time]\nevent_preset = off\n"), None);
        assert_eq!(of(""), None);
    }
}
