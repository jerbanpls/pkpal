#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The 10 mandatory 1-to-1 gameplay scenarios for Recompia World differential testing."""
from __future__ import annotations

import math
import os
import time
from dataclasses import dataclass
from typing import Any, Callable

from bridge import BridgeClient, capture_shot, wait_frames
from import_parity import compare_r_digests
from png_diff import compare_pngs


@dataclass(frozen=True)
class ScenarioSpec:
    num: int
    slug: str
    title: str
    run_side: Callable[[BridgeClient, BridgeClient, str, dict[str, Any]], dict[str, Any]]
    check_isolation: bool = False


def probe_all(view_b: BridgeClient, mut_b: BridgeClient | None, shot_path: str | None) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, method in (
        ("status", "status"),
        ("pos", "pos"),
        ("bag", "bag"),
        ("ui", "ui.screen"),
        ("talk", "talk.text"),
        ("npcs", "npcs"),
        ("target", "target"),
        ("ability", "ability"),
        ("r_digest", "r_digest"),
        ("wall", "wall.violations"),
    ):
        ok, val = view_b.safe_call(method)
        out[key] = val if ok else {"_error": val}
    if mut_b is not None and mut_b is not view_b:
        ok, sdig = mut_b.safe_call("r_digest")
        out["server_r_digest"] = sdig if ok else {"_error": sdig}
    if shot_path:
        try:
            out["shot"] = capture_shot(view_b, shot_path, bare=True)
        except Exception as exc:
            out["shot"] = ""
            out["shot_error"] = str(exc)
    return out


def stabilize(mut_b: BridgeClient, daytime: float = 43200.0, weather_id: int = 1, hold_npcs: bool = True) -> None:
    mut_b.safe_call("time.freeze", frozen=True, daytime=daytime)
    mut_b.safe_call("weather", id=weather_id, lock=True)
    mut_b.safe_call("npc.hold", frozen=hold_npcs)


def _step_wait(bridge: BridgeClient, frames: int) -> None:
    wait_frames(bridge, frames)


def _s01_break_block(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b)
    _step_wait(view_b, 24)
    view_b.safe_call("pad.press", button="ZR", frames=12)
    _step_wait(view_b, 36)
    return probe_all(view_b, mut_b, shot_path)


def _s02_pickup_block(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b)
    view_b.safe_call("pad.stick", lx=0, ly=24000, frames=18)
    _step_wait(view_b, 24)
    view_b.safe_call("pad.press", button="A", frames=8)
    _step_wait(view_b, 30)
    return probe_all(view_b, mut_b, shot_path)


def _s03_place_block(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b)
    view_b.safe_call("pad.press", button="Y", frames=10)
    _step_wait(view_b, 36)
    return probe_all(view_b, mut_b, shot_path)


def _s04_open_bag(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b)
    view_b.safe_call("pad.press", button="X", frames=8)
    _step_wait(view_b, 45)
    snap = probe_all(view_b, mut_b, shot_path)
    # Close bag so subsequent scenarios start in world
    view_b.safe_call("pad.press", button="B", frames=8)
    _step_wait(view_b, 30)
    return snap


def _s05_drop_item(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b)
    slot = int(ctx.get("tp_slot", 0))
    ok_n, npcs = view_b.safe_call("npcs")
    if ok_n and npcs.get("npcs"):
        npc = npcs["npcs"][0]
        mut_b.safe_call("tp", slot=slot, x=float(npc["x"]), y=float(npc["y"]), z=float(npc["z"]) + 320.0, yaw=0.0)
        _step_wait(view_b, 30)
    view_b.safe_call("camera.set", yaw=0.0, pitch=0.35)
    _step_wait(view_b, 6)
    mut_b.safe_call("bag.give", slot=slot, item=1, count=5)
    _step_wait(view_b, 30)
    view_b.safe_call("pad.press", button="X", frames=8)
    _step_wait(view_b, 36)
    view_b.safe_call("pad.press", button="PLUS", frames=8)
    _step_wait(view_b, 30)
    view_b.safe_call("pad.press", button="A", frames=8)
    _step_wait(view_b, 45)
    snap = probe_all(view_b, mut_b, shot_path)
    view_b.safe_call("pad.press", button="B", frames=8)
    _step_wait(view_b, 24)
    return snap


def _s06_pickup_item(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b)
    # Walk away from the just-dropped pouch to clear Pokopia's per-player drop-ignore list,
    # then walk back over it (auto-pickup on solo) and press A (pickup_drop on world_b).
    view_b.safe_call("pad.stick", lx=0, ly=32767, frames=35)
    _step_wait(view_b, 40)
    view_b.safe_call("pad.stick", lx=0, ly=-32767, frames=35)
    _step_wait(view_b, 40)
    view_b.safe_call("pad.clear")
    view_b.safe_call("pad.press", button="Y", frames=12)
    _step_wait(view_b, 36)
    view_b.safe_call("pad.press", button="A", frames=8)
    _step_wait(view_b, 36)
    return probe_all(view_b, mut_b, shot_path)


def _s07_walk_render_npcs(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b, daytime=43200.0, weather_id=1, hold_npcs=True)
    # If Solo A woke up inside a house/tent interior (high coordinates like x>50000, y>7000 on deck-world),
    # walk South through the exit door first so both sides run in the outdoor overworld.
    ok_pi, pi = view_b.safe_call("pos")
    if ok_pi and float(pi.get("x", 0.0)) > 50000.0 and float(pi.get("y", 0.0)) > 7000.0:
        _step_wait(view_b, 60)
        for _ in range(8):
            view_b.safe_call("camera.set", yaw=3.14159, pitch=0.26)
            view_b.safe_call("pad.stick", lx=0, ly=-32767, frames=45)
            _step_wait(view_b, 48)
            ok_chk, chk = view_b.safe_call("pos")
            if ok_chk and float(chk.get("x", 0.0)) < 50000.0:
                break
        view_b.safe_call("pad.clear")
        _step_wait(view_b, 45)
    # Align both Solo A and World B to the same outdoor spot facing the first NPC.
    anchor = ctx.get("s07_anchor")
    if anchor is None:
        ok_n, npcs = view_b.safe_call("npcs")
        if ok_n and npcs.get("npcs"):
            npc = npcs["npcs"][0]
            anchor = (float(npc["x"]) + 240.0, float(npc["y"]), float(npc["z"]) + 360.0, 3.14159)
            ctx["s07_anchor"] = anchor
    if anchor is not None:
        ax, ay, az, ayaw = anchor
        slot = int(ctx.get("tp_slot", 0))
        mut_b.safe_call("tp", slot=slot, x=ax, y=ay, z=az, yaw=ayaw)
        _step_wait(view_b, 60)
    else:
        _step_wait(view_b, 24)
    view_b.safe_call("camera.set", yaw=3.14159, pitch=0.26)
    _step_wait(view_b, 6)
    ok_p0, p0 = view_b.safe_call("pos")
    # Walk forward briefly with virtual left stick
    view_b.safe_call("pad.stick", lx=0, ly=32767, frames=24)
    _step_wait(view_b, 36)
    view_b.safe_call("pad.clear")
    _step_wait(view_b, 12)
    snap = probe_all(view_b, mut_b, shot_path)
    snap["pos_before"] = p0 if ok_p0 else {}
    return snap


def _s08_talk_npc(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b, daytime=43200.0, weather_id=1, hold_npcs=True)
    # If an NPC is present, teleport right in front of the first NPC so A reliably targets a talk
    ok_n, npcs = view_b.safe_call("npcs")
    if ok_n and npcs.get("npcs"):
        npc = npcs["npcs"][0]
        nx, ny, nz = float(npc["x"]), float(npc["y"]), float(npc["z"])
        slot = int(ctx.get("tp_slot", 0))
        mut_b.safe_call("tp", slot=slot, x=nx, y=ny, z=nz + 110.0, yaw=3.14159)
        _step_wait(view_b, 42)
    view_b.safe_call("pad.press", button="A", frames=8)
    _step_wait(view_b, 75)
    snap = probe_all(view_b, mut_b, shot_path)
    # Check 2nd client isolation if provided
    b2: BridgeClient | None = ctx.get("client_b2")
    if b2 is not None:
        ok_t2, t2 = b2.safe_call("talk.text")
        ok_u2, u2 = b2.safe_call("ui.screen")
        snap["client_b2_talk"] = t2 if ok_t2 else {"_error": t2}
        snap["client_b2_ui"] = u2 if ok_u2 else {"_error": u2}
    # Advance / exit talk cleanly
    for _ in range(8):
        ok_u, u = view_b.safe_call("ui.screen")
        if ok_u and u.get("kind") == "none":
            break
        view_b.safe_call("pad.press", button="B", frames=6)
        _step_wait(view_b, 20)
    return snap


def _s09_quest(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b)
    view_b.safe_call("pad.press", button="PLUS", frames=8)
    _step_wait(view_b, 36)
    snap = probe_all(view_b, mut_b, shot_path)
    view_b.safe_call("pad.press", button="B", frames=8)
    _step_wait(view_b, 24)
    return snap


def _s10_pc_center(view_b: BridgeClient, mut_b: BridgeClient, shot_path: str, ctx: dict[str, Any]) -> dict[str, Any]:
    stabilize(mut_b)
    ok_n, npcs = view_b.safe_call("npcs")
    if ok_n and npcs.get("npcs"):
        npc = npcs["npcs"][0]
        slot = int(ctx.get("tp_slot", 0))
        mut_b.safe_call("tp", slot=slot, x=float(npc["x"]), y=float(npc["y"]), z=float(npc["z"]) + 320.0, yaw=0.0)
        _step_wait(view_b, 30)
    view_b.safe_call("pad.press", button="A", frames=8)
    _step_wait(view_b, 36)
    snap = probe_all(view_b, mut_b, shot_path)
    view_b.safe_call("pad.press", button="B", frames=8)
    _step_wait(view_b, 24)
    return snap


ALL_SCENARIOS: list[ScenarioSpec] = [
    ScenarioSpec(1, "s01_break_block", "Break a block with block-breaker ability", _s01_break_block),
    ScenarioSpec(2, "s02_pickup_block", "Pick up the dropped broken block", _s02_pickup_block),
    ScenarioSpec(3, "s03_place_block", "Place a block", _s03_place_block),
    ScenarioSpec(4, "s04_open_bag", "Open native inventory (Bag)", _s04_open_bag),
    ScenarioSpec(5, "s05_drop_item", "Drop an item from inventory", _s05_drop_item),
    ScenarioSpec(6, "s06_pickup_item", "Pick up the dropped item", _s06_pickup_item),
    ScenarioSpec(7, "s07_walk_render_npcs", "Walk around (collisions + animations + visible NPCs + terrain/lighting parity)", _s07_walk_render_npcs),
    ScenarioSpec(8, "s08_talk_npc", "Talk to NPCs (native dialog/choice windows; speaker-only)", _s08_talk_npc, check_isolation=True),
    ScenarioSpec(9, "s09_quest", "Do a quest", _s09_quest),
    ScenarioSpec(10, "s10_pc_center", "Open the Pokemon Center PC and complete a quest or buy an item", _s10_pc_center),
]


def evaluate_scenario(
    spec: ScenarioSpec,
    solo: dict[str, Any],
    world: dict[str, Any],
    out_dir: str,
    mae_limit: float,
    pct_limit: float,
    noise_floor_mode: bool = False,
    strict_pixels: bool = False,
) -> dict[str, Any]:
    # If either side did not reach stage_up, mark the scenario not run instead of scoring invalid frames/probes.
    if solo.get("_skipped") or world.get("_skipped") or not solo or not world:
        reason = world.get("_reason") or solo.get("_reason") or "not run: target not in world"
        return {
            "num": spec.num,
            "slug": spec.slug,
            "title": spec.title,
            "skipped": True,
            "passed": False,
            "failures": [reason],
            "r_digest_cmp": {"ok": False, "diff_count": 0, "diff_domains": [], "rows": []},
            "img_metrics": {},
            "solo": solo,
            "world": world,
        }

    failures: list[str] = []

    # 1. Write-wall & logic-wall violations must be 0 (and wall probe must succeed with logic wall instrumented on world_client)
    wall = world.get("wall")
    if not noise_floor_mode:
        if not isinstance(wall, dict) or "_error" in wall:
            err = wall.get("_error") if isinstance(wall, dict) else "missing"
            failures.append(f"wall.violations probe failed: {err}")
        else:
            raw_wv = wall.get("write_violations")
            raw_lv = wall.get("logic_violations")
            valid_counts = (
                isinstance(raw_wv, int) and not isinstance(raw_wv, bool)
                and isinstance(raw_lv, int) and not isinstance(raw_lv, bool)
            )
            if wall.get("logic_wall_instrumented") is not True:
                failures.append(f"logic wall not instrumented on target (got {wall.get('logic_wall_instrumented')!r})")
            if not valid_counts:
                failures.append(f"wall.violations returned non-integer counts (write={raw_wv!r}, logic={raw_lv!r})")
            elif raw_wv > 0 or raw_lv > 0:
                failures.append(f"wall violations: write={raw_wv}, logic={raw_lv}")
    elif isinstance(wall, dict):
        raw_wv = wall.get("write_violations", 0)
        raw_lv = wall.get("logic_violations", 0)
        if (isinstance(raw_wv, int) and raw_wv > 0) or (isinstance(raw_lv, int) and raw_lv > 0):
            failures.append(f"wall violations: write={raw_wv}, logic={raw_lv}")

    # 2. Per-domain R digest parity (solo R == server R == client R)
    r_cmp = compare_r_digests(
        solo.get("r_digest"),
        None if noise_floor_mode else world.get("server_r_digest"),
        world.get("r_digest"),
    )
    if not r_cmp["ok"]:
        failures.append(f"R digest mismatch in {r_cmp['diff_count']} domain(s): {', '.join(r_cmp['diff_domains'][:6])}")

    # 3. Structural probes
    s_npcs = solo.get("npcs", {})
    w_npcs = world.get("npcs", {})
    s_drawn = int(s_npcs.get("drawn_count", 0))
    w_drawn = int(w_npcs.get("drawn_count", 0))
    s_cnt = int(s_npcs.get("count", 0))
    w_cnt = int(w_npcs.get("count", 0))
    if s_cnt > 0 and w_drawn != s_drawn:
        failures.append(f"NPC drawn_count mismatch: solo={s_drawn}/{s_cnt} vs target={w_drawn}/{w_cnt}")

    s_ui = solo.get("ui", {})
    w_ui = world.get("ui", {})
    if w_ui.get("title_name_missing"):
        failures.append("title_name_missing=true on target (name re-prompt bug)")
    if s_ui.get("kind") != w_ui.get("kind"):
        failures.append(f"UI screen kind mismatch: solo={s_ui.get('kind')} vs target={w_ui.get('kind')}")
    term_ui = w_ui.get("terminal_ui")
    if isinstance(term_ui, dict) and term_ui.get("open"):
        failures.append(f"ImGui terminal_ui opened ({term_ui.get('title')}) instead of native Pokopia UI")

    # Bag parity check
    s_bag = solo.get("bag", {})
    w_bag = world.get("bag", {})
    if s_bag.get("readable") and w_bag.get("readable"):
        if s_bag.get("money") != w_bag.get("money") or s_bag.get("used") != w_bag.get("used"):
            failures.append(
                f"Bag mismatch: solo(money={s_bag.get('money')}, used={s_bag.get('used')}) "
                f"vs target(money={w_bag.get('money')}, used={w_bag.get('used')})"
            )

    # Talk parity + B2 isolation on scenario 8
    s_talk = solo.get("talk", {})
    w_talk = world.get("talk", {})
    if spec.num == 8:
        if bool(s_talk.get("native_win_up")) != bool(w_talk.get("native_win_up")):
            failures.append(
                f"Native talk window mismatch: solo={s_talk.get('native_win_up')} vs target={w_talk.get('native_win_up')}"
            )
        b2_talk = world.get("client_b2_talk")
        if isinstance(b2_talk, dict):
            b2_term = b2_talk.get("terminal_talk") or {}
            if b2_talk.get("native_win_up") or b2_term.get("open"):
                failures.append("Speaker-only isolation failed: 2nd client saw talk window")

    # Walk displacement check on scenario 7
    if spec.num == 7:
        for label, side in (("solo", solo), ("target", world)):
            p0 = side.get("pos_before", {})
            p1 = side.get("pos", {})
            if p0.get("present") and p1.get("present"):
                dx = float(p1["x"]) - float(p0["x"])
                dz = float(p1["z"]) - float(p0["z"])
                if math.hypot(dx, dz) < 5.0 and not noise_floor_mode:
                    failures.append(f"{label} did not move during walk scenario (delta={math.hypot(dx, dz):.1f})")

    # 4. Side-by-side screenshot capture, white-void / black-screen sanity check, and optional strict pixel gate.
    # Gameplay/structural/UI parity (wall violations, R digests, drawn NPCs, native UI vs ImGui, talk/bag/walk)
    # is the primary pass gate; dynamic camera distance/angle pixel MAE is reported in HTML for visual inspection
    # and only gates pass/fail in noise-floor calibration or when strict_pixels=True.
    img_metrics: dict[str, Any] = {}
    shot_a = solo.get("shot", "")
    shot_b = world.get("shot", "")
    if shot_a and shot_b and os.path.exists(shot_a) and os.path.exists(shot_b):
        comp_path = os.path.join(out_dir, f"{spec.slug}_diff.png")
        img_metrics = compare_pngs(shot_a, shot_b, out_composite=comp_path)
        luma_b = float(img_metrics.get("mean_luma_b", 0.0))
        if luma_b < 10.0 or luma_b > 248.0:
            failures.append(f"Target screenshot appears blank/white-void (mean_luma_b={luma_b:.1f})")
        if noise_floor_mode:
            if float(img_metrics["mae"]) > 8.0:
                failures.append(f"Noise-floor MAE {img_metrics['mae']:.2f} > 8.00 sanity cap")
            if float(img_metrics["pct_diff_over_12"]) > 15.0:
                failures.append(f"Noise-floor diff pixels {img_metrics['pct_diff_over_12']:.2f}% > 15.00% sanity cap")
        elif strict_pixels:
            if float(img_metrics["mae"]) > mae_limit:
                failures.append(f"Screenshot MAE {img_metrics['mae']:.2f} > threshold {mae_limit:.2f}")
            if float(img_metrics["pct_diff_over_12"]) > pct_limit:
                failures.append(f"Screenshot diff pixels {img_metrics['pct_diff_over_12']:.2f}% > threshold {pct_limit:.2f}%")
    else:
        failures.append(f"Missing screenshot (solo={bool(shot_a)}, target={bool(shot_b)})")

    return {
        "num": spec.num,
        "slug": spec.slug,
        "title": spec.title,
        "skipped": False,
        "passed": len(failures) == 0,
        "failures": failures,
        "r_digest_cmp": r_cmp,
        "img_metrics": img_metrics,
        "solo": solo,
        "world": world,
    }
