// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The Settings page against the runtime's generated schemas (runtime/docs/*_schema.json, written from the runtime's own tables): every
//! key is there and may be written, every default is the runtime's, and every value offered is one it takes. And the schema's extras:
//! a switch is off unless the runtime's table says otherwise.

use super::*;
use crate::players::quality::SCALE;
use serde_json::Value;

const CONTROLS: &str = include_str!("../../../../runtime/docs/controls_schema.json");
const PKP: &str = include_str!("../../../../runtime/docs/pkp_ini_schema.json");

fn schema(text: &str) -> Value {
    serde_json::from_str(text).unwrap()
}

fn text<'a>(row: &'a Value, name: &str) -> &'a str {
    row[name].as_str().unwrap_or("")
}

fn rows<'a>(schema: &'a Value, section: &str) -> &'a Vec<Value> {
    schema["sections"].as_array().unwrap().iter().find(|s| text(s, "name") == section).unwrap()["keys"].as_array().unwrap()
}

fn row(schema: &Value, key: Key) -> Value {
    assert_eq!(key.0, File::Controls);
    let found = rows(schema, key.1).iter().find(|k| text(k, "key") == key.2);
    let row = found.unwrap_or_else(|| panic!("[{}] {} is not in the runtime's schema", key.1, key.2)).clone();
    let retired = schema["retired"].as_array().unwrap();
    assert!(!retired.iter().any(|r| text(r, "section") == key.1 && text(r, "key") == key.2), "{} is retired", key.2);
    assert_ne!(row["read_only"], true, "{} is read only", key.2);
    row
}

/// A value the runtime takes for this key.
fn takes(row: &Value, value: &str) -> bool {
    if let Some(choices) = row["choices"].as_array() {
        return choices.iter().any(|c| c == value);
    }
    if row["auto"] == value {
        return true;
    }
    match text(row, "type") {
        "bool" => matches!(value, "0" | "1" | "true" | "false"),
        kind @ ("int" | "real") => value.parse::<f64>().is_ok_and(|n| {
            (kind == "real" || n.fract() == 0.0)
                && ((row["zero_ok"] == true && n == 0.0)
                    || (row["min"].as_f64().is_none_or(|min| n >= min) && row["max"].as_f64().is_none_or(|max| n <= max)))
        }),
        _ => true,
    }
}

#[test]
fn every_choice_is_one_the_game_takes() {
    let schema = schema(CONTROLS);
    for Choice(_, key, default, all) in [&WINDOWS, &LIMITS, &UPSCALERS, &ICON_SETS, &CONTROLLERS] {
        let row = row(&schema, *key);
        assert_eq!(text(&row, "default"), *default, "{}", key.2);
        assert!(all.iter().any(|(value, _)| value == default), "{}: its default is not offered", key.2);
        for (value, _) in *all {
            assert!(takes(&row, value), "{} = {value}", key.2);
        }
    }
    for (key, default) in [(LANGUAGE, "auto"), (WIDTH, "1280"), (HEIGHT, "720"), (PRESET, PRESETS[0].0), (VSYNC, "0"), (SHADER_NOTE, "1"), (VOLUME, "1")] {
        assert_eq!(text(&row(&schema, key), "default"), default, "{}", key.2);
    }
    for size in SIZES {
        let (w, h) = size.split_once('x').unwrap();
        assert!(takes(&row(&schema, WIDTH), w) && takes(&row(&schema, HEIGHT), h), "{size}");
    }
    for key in KEYS {
        row(&schema, key);
    }
}

#[test]
fn every_preset_is_one_the_game_takes() {
    let schema = schema(CONTROLS);
    for preset in &PRESETS {
        for (key, value) in preset_lines("laptop", preset) {
            let value = value.unwrap();
            assert!(takes(&row(&schema, key), value), "{}: {} = {value}", preset.0, key.2);
        }
    }
    assert!(takes(&row(&schema, PRESET), "custom"));
}

#[test]
fn a_device_preset_takes_its_size_and_frame_limit_with_it() {
    let schema = schema(CONTROLS);
    let high = PRESETS.iter().find(|p| p.0 == "high").unwrap();
    for key in [SCALE, FPS] {
        let written = |before| preset_lines(before, high).into_iter().find(|(k, _)| k.2 == key.2).and_then(|(_, value)| value);
        assert_eq!(written("laptop"), Some(text(&row(&schema, key), "default")), "{}", key.2);
        assert_eq!((written("ultra"), written("custom")), (None, None), "{}", key.2);
    }
}

#[test]
fn the_check_refuses_what_the_game_refuses() {
    let schema = schema(CONTROLS);
    assert!(!takes(&row(&schema, WINDOW), "fullscreen"));
    assert!(!takes(&row(&schema, CONTROLLER), "9"));
    assert!(!takes(&row(&schema, CONTROLLER), "1.5"));
    assert!(!takes(&row(&schema, VSYNC), "auto"));
}

/// A release runs this too, so a launcher whose schema was changed for a test build does not ship.
#[test]
fn an_extra_is_off_exactly_when_the_runtime_says_so() {
    let schema = schema(PKP);
    let extras: Vec<&Value> = rows(&schema, "pkp").iter().filter(|k| text(k, "group") == "gameplay").collect();
    assert!(!extras.is_empty());
    let is_switch = |k: &Value| k["parent"].is_null();
    for k in &extras {
        let name = text(k, "key");
        if is_switch(k) {
            let default = if k["opt_in"] == true { "0" } else { "1" };
            assert_eq!((text(k, "type"), text(k, "default")), ("bool", default), "{name}");
        } else {
            let parent = extras.iter().find(|p| p["key"] == k["parent"]);
            assert!(parent.is_some_and(|p| is_switch(p) && p["hidden"] != true), "{name}: its parent is not a switch that is shown");
        }
    }
}
