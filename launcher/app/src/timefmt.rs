// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Times: UTC in the names of files and in logs, this PC's clock where the player reads them.

/// (year, month, day) of a day count since 1970-01-01 (Howard Hinnant's civil_from_days).
fn civil(days: i64) -> (i64, u32, u32) {
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let m = if mp < 10 { mp + 3 } else { mp - 9 } as u32;
    (yoe + era * 400 + if m <= 2 { 1 } else { 0 }, m, d)
}

fn parts(secs: u64) -> (i64, u32, u32, u64, u64, u64) {
    let (y, m, d) = civil((secs / 86_400) as i64);
    let t = secs % 86_400;
    (y, m, d, t / 3600, t / 60 % 60, t % 60)
}

/// `20261212-052301`, for folder names.
pub fn compact(secs: u64) -> String {
    let (y, m, d, h, mi, s) = parts(secs);
    format!("{:04}{:02}{:02}-{:02}{:02}{:02}", y, m, d, h, mi, s)
}

/// `2026-12-12 05:23:01` by this PC's clock. With seconds: two copies are often made in one minute.
pub fn human(secs: u64) -> String {
    in_zone(secs, &chrono::Local)
}

fn in_zone<Z: chrono::TimeZone<Offset: std::fmt::Display>>(secs: u64, zone: &Z) -> String {
    let time = i64::try_from(secs).ok().and_then(|secs| zone.timestamp_opt(secs, 0).single());
    time.map_or_else(String::new, |t| t.format("%Y-%m-%d %H:%M:%S").to_string())
}

/// Seconds since the epoch of an ISO time such as `2026-12-12T05:16:01Z`.
pub fn parse_iso(s: &str) -> Option<u64> {
    let b = s.as_bytes();
    if b.len() < 19 {
        return None;
    }
    let n = |r: std::ops::Range<usize>| s.get(r)?.parse::<i64>().ok();
    let (y, mo, d, h, mi, se) = (n(0..4)?, n(5..7)?, n(8..10)?, n(11..13)?, n(14..16)?, n(17..19)?);
    // days_from_civil
    let y2 = if mo <= 2 { y - 1 } else { y };
    let era = y2.div_euclid(400);
    let yoe = y2.rem_euclid(400);
    let doy = (153 * (if mo > 2 { mo - 3 } else { mo + 9 }) + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    let days = era * 146_097 + doe - 719_468;
    u64::try_from(days * 86_400 + h * 3600 + mi * 60 + se).ok()
}

pub fn now() -> u64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0)
}

#[cfg(test)]
mod tests {
    #[test]
    fn round_trip() {
        let t = super::parse_iso("2026-12-12T05:16:01Z").unwrap();
        assert_eq!(super::compact(t), "20261212-051601");
    }

    #[test]
    fn a_player_reads_the_time_of_their_own_clock() {
        // an hour and a half east of Greenwich, so past midnight, and seven hours west
        let zone = |minutes: i32| chrono::FixedOffset::east_opt(minutes * 60).unwrap();
        let t = super::parse_iso("2026-12-31T22:45:09Z").unwrap();
        assert_eq!(super::in_zone(t, &zone(90)), "2027-01-01 00:15:09");
        assert_eq!(super::in_zone(t, &zone(-420)), "2026-12-31 15:45:09");
        assert_eq!(super::human(t), super::in_zone(t, &chrono::Local));
        assert_ne!(super::human(t), super::human(t + 1), "two copies of one minute");
    }
}
