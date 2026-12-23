// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The gate of the log zip: made-up names, addresses and codes go in, none comes out; and nothing here can send anything.

use super::*;
use crate::care::redact::Facts;
use crate::config::Config;
use crate::jobs::Outcome;
use std::io::Read;
use std::sync::Arc;

/// (name, text) of each entry, read back from the local headers.
fn entries(zip: &[u8]) -> Vec<(String, String)> {
    let at = |p: usize, n: usize| zip[p..p + n].iter().rev().fold(0usize, |v, &b| v << 8 | b as usize);
    let (mut p, mut out) = (0, Vec::new());
    while zip[p..].starts_with(b"PK\x03\x04") {
        let (packed, name_len) = (at(p + 18, 4), at(p + 26, 2));
        let data = p + 30 + name_len + at(p + 28, 2);
        let mut text = String::new();
        flate2::read::DeflateDecoder::new(&zip[data..data + packed]).read_to_string(&mut text).unwrap();
        out.push((String::from_utf8_lossy(&zip[p + 30..p + 30 + name_len]).into_owned(), text));
        p = data + packed;
    }
    out
}

#[test]
fn the_zip_holds_no_names_addresses_or_codes() {
    let dir = fsutil::TestDir::new("logs");
    let (game, launcher) = (dir.join("Zelda games"), dir.join("launcher"));
    let write = |p: PathBuf, text: &str| fsutil::write_atomic(&p, text.as_bytes()).unwrap();
    let uid = "00112233445566778899aabbccddeeff";
    write(game.join("profiles.json"), r#"{"version":2,"active":"p00112233","profiles":[{"id":"p00112233","name":"Marisol Vega"}]}"#);
    write(game.join("profiles/p00112233/profile.json"), &format!(r#"{{"nickname":"Sunny","uid":"{uid}","net_uid":"ffeeddccbbaa99887766554433221100"}}"#));
    write(game.join("profiles/p00112233/player.ini"), "[account]\nnickname = Pebble\n");
    write(game.join("pkp.ini"), "[net]\nserver = play.smith-family.net:39660\npassword = hunter2x\nroom_code = ABCD-1234-EFGH-5678\n; cloud_server = 10.1.2.3\ncloud_portal = https://door.example.org/x\n[account]\nnickname = Tulip\n[video]\nvsync = 1\n");
    write(game.join("controls.ini"), "[mouse]\nyaw = 0.5\n");
    let log = format!(
        "boot\nsave /home/quentin/pkp/save/{uid} and C:\\Users\\Quentin\\x and /run/media/otherperson/SD and Z:\\home\\stranger\\g\n\
         ldn: Link Play host 192.168.7.9:39660 (Grandma Jo, 1 open room)\n\
         ldn: relay play.smith-family.net:39660 connected\nldn: relay old.neighbour-host.de:39660: timed out\n\
         relay: registering server id 'our-kitchen' with 203.0.113.9:1 every 5 s\n\
         connect fe80::1c2b:3aff:fe4d:5e6f%eth0 mac 3c:22:fb:12:34:56 mail someone@example.com\n\
         ldn: room code WXYZ-9999-QRST-0000 (new)\ninvite PKCOOP1.abcDEF_12\nsee https://door.example.org/join?x=1\n\
         SDL3: 48000 Hz, 2 channels, device Marisol's AirPods\nSDL3: device 'Kim's Buds' does not open, using the default device\n\
         xaudio2: output device (default): Headset of Robin [{{0.0.0}}]\n\
         Marisol Vega and SUNNY and Pebble and Tulip joined from kitchen-pc by quentin; token 0123456789abcdef x\n\
         Steam/userdata/87654321/config\nframe 12 at pkp_main.cpp:431 code 0x00007ffe12345678\n"
    );
    write(game.join("pkp.log"), &log);
    write(game.join("pkp_crash.txt"), "crash in /home/quentin/pkp\n");
    write(launcher.join(log::FILE), "20261222-000000 start PKPal on Linux for quentin\n");
    write(game.join("save/account/slot.dat"), "SAVEDATA");
    write(game.join("launcher.json"), "{}");

    let facts = Facts { homes: vec!["/home/quentin".into()], users: vec!["quentin".into()], pcs: vec!["kitchen-pc".into()] };
    let private = Private::of(&game, &Config::default(), &facts);
    let mut zip = Vec::new();
    let outcome = Job::here("tab.settings", Arc::new(|_| ()), |_| (), |job| {
        zip = bundle(job, &game, &launcher, &private)?;
        Ok(String::new())
    });
    assert!(matches!(outcome, Outcome::Done(_)), "{outcome:?}");
    let files = entries(&zip);
    let names: Vec<&str> = files.iter().map(|(n, _)| n.as_str()).collect();
    assert_eq!(names, ["system.txt", "logs/pkp.log", "logs/pkp_crash.txt", "launcher/launcher.log", "settings/pkp.ini", "settings/controls.ini"]);
    let all: String = files.iter().map(|(_, t)| t.as_str()).collect::<String>().to_lowercase();
    for secret in [
        "quentin", "kitchen-pc", "marisol", "vega", "sunny", "pebble", "tulip", "grandma", "airpods", "buds", "robin", "otherperson", "stranger",
        "192.168.7.9", "203.0.113.9", "10.1.2.3", "fe80", "3c:22:fb", "someone@", "smith-family", "neighbour", "door.example", "our-kitchen",
        "hunter2x", "abcd-1234", "wxyz-9999", "pkcoop1.", "savedata", "0123456789abcdef", "00112233", "ffeeddccbbaa", "87654321", "zelda",
    ] {
        assert!(!all.contains(secret), "{secret} is still there:\n{all}");
    }
    for kept in ["boot", "frame 12 at pkp_main.cpp:431 code 0x00007ffe12345678", "vsync = 1", "yaw = 0.5", "open room", "connected", "crash in ~/pkp"] {
        assert!(all.contains(kept), "{kept} is gone:\n{all}");
    }
}

#[test]
fn a_cut_log_starts_at_a_whole_line() {
    let dir = fsutil::TestDir::new("tail");
    let file = dir.join("big.log");
    std::fs::write(&file, format!("{}\nlast\n", "x".repeat(MAX_FILE as usize))).unwrap();
    assert_eq!(tail_of(&file).unwrap(), "[earlier lines left out]\nlast\n");
    assert_eq!(tail_of(&dir.join("none")), None);
}

/// An address the player typed, whether the game could use it or not, and whether the settings still have it.
#[test]
fn the_zip_holds_no_address_that_was_ever_typed() {
    let dir = fsutil::TestDir::new("typed");
    let (game, launcher) = (dir.join("game"), dir.join("launcher"));
    let write = |p: PathBuf, text: &str| fsutil::write_atomic(&p, text.as_bytes()).unwrap();
    // of the many below the settings have only these
    write(game.join("pkp.ini"), "[net]\nserver = attic:47610\ncloud_server = 10.9.8.7\n; see docs/CONFIG.md\n");
    let refused = [
        "zoe.duckdns.org", "ZOE.DUCKDNS.ORG", "Zoe.DuckDns.org:47610", "zoe.rs", "zoe.rs:47610", "cellar", "CELLAR:47610", "my_box.zoe.example",
        "2001:db8::17", "[2001:DB8::17]:47610", "dead:beef::cafe", "fe80::17%eth0", "zoë.example.org", "203.0.113.300",
    ];
    // as the launcher writes them now, and as its first test build did
    let mut lines: String = refused.iter().map(|a| format!("20261222-000000 window {}\n", crate::net::bad_address(a).log_line())).collect();
    lines += &refused.map(|a| format!("20261222-000000 window This is no address the game can use: {a}\n")).concat();
    lines += "20261222-000001 job done\n";
    write(launcher.join(log::FILE), &lines);
    write(launcher.join(format!("{}.1", log::FILE)), &lines);
    let log: String = [
        "ldn: relay zoe.duckdns.org: no answer", "ldn: relay ZOE.DUCKDNS.ORG:47610 gone", "resolve zoe.example.net.", "ldn: relay zoe.home.arpa timed out",
        "ldn: relay (zoe.com) and zoe.de, zoe.local", "host=my_box.zoe.example", "ldn: relay ATTIC and attic:5 up", "udp [2001:db8::17]:39660",
        "udp 2001:DB8::17 and DEAD:BEEF::CAFE", "relay zoe.home.rs:47610 zoe.xn--p1ai", "last 198.51.100.4:39660", "zoe.app:47610 zoe.io z.zoe:5",
    ].map(|l| format!("{l}\n")).concat();
    let kept = [
        "[nvn.pool] 12 kept", "[mem.heap] ok", "j.role 3", "libpkp_rt.so", "libc.so.6", "pkp_main.cpp:431", "shader_order.txt", "stgdat01.bin", "preload.pack.new",
        "setup.rs:72", "PKPal.app", "PKPal 1.0.0-pre1", "x86_64-linux-gnu", "concurrent.futures.process.BrokenProcessPool", "e.g. this", "https://github.com/jerbanpls/pkpal", "std::max",
    ];
    write(game.join("pkp.log"), &(log + &kept.join("\n")));

    let private = Private::of(&game, &Config::default(), &Facts { homes: vec![], users: vec![], pcs: vec![] });
    let mut zip = Vec::new();
    Job::here("tab.settings", Arc::new(|_| ()), |_| (), |job| {
        zip = bundle(job, &game, &launcher, &private)?;
        Ok(String::new())
    });
    let files = entries(&zip);
    assert_eq!(files.len(), 5);
    let all: String = files.iter().map(|(n, t)| format!("{n}\n{t}\n")).collect::<String>().to_lowercase();
    for secret in ["zoe", "zoë", "duckdns", "cellar", "attic", "my_box", "db8", "beef", "cafe", "fe80", "203.0.113", "10.9.8.7", "198.51.100", "home.arpa", "p1ai"] {
        assert!(!all.contains(secret), "{secret} is still there:\n{all}");
    }
    for kept in kept.iter().chain(&["this is no address the game can use: [", "000001 job done", "docs/config.md"]) {
        assert!(all.contains(&kept.to_lowercase()), "{kept} is gone:\n{all}");
    }
}

/// Of all of care/, only the update talks to the internet; it runs when the window or the command line calls it.
#[test]
fn only_the_update_can_send_anything() {
    let folder = Path::new(env!("CARGO_MANIFEST_DIR")).join("src/care");
    for entry in std::fs::read_dir(folder).unwrap().flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        if name == "update.rs" || name.ends_with("tests.rs") {
            continue;
        }
        let text = std::fs::read_to_string(entry.path()).unwrap();
        for word in ["ureq", "TcpStream", "UdpSocket", "std::net::Tcp", "open_url"] {
            assert!(!text.contains(word), "{name}: {word}");
        }
    }
    for start in ["lib.rs", "main.rs"] {
        let text = std::fs::read_to_string(Path::new(env!("CARGO_MANIFEST_DIR")).join("src").join(start)).unwrap();
        assert!(!text.contains("care::"), "{start}");
    }
}
