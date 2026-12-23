#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompia World 1-to-1 differential test runner (M2 harness).

Modes:
  --mode noise-floor   Runs Solo A1 vs Solo A2 on fresh copies of the same save to calibrate screenshot noise floor.
  --mode diff          Runs Solo A vs recompia-server + recompia-world B (+ optional B2) on fresh copies of the same save.
  --mode reconnect     Runs recompia-server + N consecutive recompia-world sessions from an empty client save dir (M4 gate).

Never mutates the source save: always copies into a scratch folder under --work-dir.
Never moves real OS mouse/keyboard: drives processes exclusively through kTestBridgeFeature virtual pad.* RPCs.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
from typing import Any

from bridge import BridgeClient, BridgeError, capture_shot, wait_stage_up
from import_parity import check_boot_import_parity, check_scratch_copy_parity
from report import write_html_report
from scenarios import ALL_SCENARIOS, evaluate_scenario, stabilize

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
DEFAULT_EXEFS = os.environ.get("PKP_EXEFS", os.path.join(REPO_ROOT, "game", "dump", "exefs"))
DEFAULT_ROMFS = os.environ.get("NXRT_FS_ROMFS", os.path.join(REPO_ROOT, "game", "dump", "romfs"))
DEFAULT_SHADER_CACHE = os.environ.get("NXRT_NVN_SHADER_CACHE", "")
DEFAULT_SOLO_EXE = os.path.join(REPO_ROOT, "game-build", "build", "exe", "pkp.exe")
DEFAULT_WORLD_EXE = os.path.join(REPO_ROOT, "game-build", "build", "world-exe", "recompia-world.exe")
DEFAULT_SERVER_EXE = os.path.join(REPO_ROOT, "game-build", "build", "world-exe", "recompia-server.exe")
DEFAULT_WORK_DIR = os.path.join(REPO_ROOT, "work", "world-diff")


def say(msg: str) -> None:
    print(time.strftime("%H:%M:%S ") + msg, flush=True)


def copy_save_scratch(src: str, dst: str) -> None:
    """Copies only account save files (account/, play_time.ini, world-server/ if present) into a fresh scratch dir."""
    if os.path.exists(dst):
        shutil.rmtree(dst)
    os.makedirs(dst, exist_ok=True)
    acct_src = os.path.join(src, "account")
    if os.path.isdir(acct_src):
        def _ignore(_dir: str, names: list[str]) -> list[str]:
            return [n for n in names if ".work." in n]
        shutil.copytree(acct_src, os.path.join(dst, "account"), ignore=_ignore)
    for fn in ("play_time.ini", "server.toml"):
        p = os.path.join(src, fn)
        if os.path.isfile(p):
            shutil.copy2(p, os.path.join(dst, fn))


def base_env(bridge_port: int, romfs: str, shader_cache: str, extra: dict[str, str] | None = None) -> dict[str, str]:
    env = dict(os.environ)
    env["NXRT_TEST_BRIDGE_PORT"] = str(bridge_port)
    if romfs:
        env["NXRT_FS_ROMFS"] = romfs
    if shader_cache:
        env["NXRT_NVN_SHADER_CACHE"] = shader_cache
    env["NXRT_NVN_PIPELINE_CACHE_SAVE"] = "off"
    env["NXRT_PLAY_MUTE"] = "1"
    env["NXRT_DISPLAY_WINDOW_WIDTH"] = "1280"
    env["NXRT_DISPLAY_WINDOW_HEIGHT"] = "720"
    env["NXRT_DISPLAY_FULLSCREEN"] = "0"
    env["NXRT_DISPLAY_VSYNC"] = "0"
    if extra:
        env.update(extra)
    return env


def launch_proc(exe: str, args: list[str], env: dict[str, str], log_path: str) -> subprocess.Popen[bytes]:
    os.makedirs(os.path.dirname(os.path.abspath(log_path)), exist_ok=True)
    lf = open(log_path, "wb")
    say(f"launch {os.path.basename(exe)} {' '.join(args)}")
    p = subprocess.Popen([exe, *args], cwd=os.path.dirname(os.path.abspath(exe)), env=env, stdout=lf, stderr=subprocess.STDOUT)
    p._world_diff_log = lf  # type: ignore[attr-defined]
    return p


def stop_proc(p: subprocess.Popen[bytes] | None) -> None:
    if p is None:
        return
    try:
        if p.poll() is None:
            p.terminate()
            try:
                p.wait(timeout=8)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait(timeout=5)
    finally:
        lf = getattr(p, "_world_diff_log", None)
        if lf is not None:
            try:
                lf.close()
            except OSError:
                pass


def parse_scenarios(raw: str) -> list[int]:
    if raw.strip().lower() == "all":
        return [s.num for s in ALL_SCENARIOS]
    return [int(x.strip()) for x in raw.split(",") if x.strip()]


def run_solo_pass(
    label: str,
    solo_exe: str,
    exefs: str,
    romfs: str,
    shader_cache: str,
    save_src: str,
    scratch_dir: str,
    port: int,
    scenario_nums: list[int],
    out_dir: str,
    timeout: float,
    shared_ctx: dict[str, Any] | None = None,
) -> tuple[dict[str, Any], dict[int, dict[str, Any]]]:
    save_dir = os.path.join(scratch_dir, f"save_{label}")
    copy_save_scratch(save_src, save_dir)
    env = base_env(port, romfs, shader_cache, {"NXRT_FS_SAVE_DIR": save_dir})
    log_path = os.path.join(out_dir, f"{label}.log")
    proc = launch_proc(solo_exe, ["--exefs", exefs, "--log", log_path], env, os.path.join(out_dir, f"{label}_stdout.log"))
    br = BridgeClient(label, port)
    results: dict[int, dict[str, Any]] = {}
    boot_info: dict[str, Any] = {}
    try:
        br.connect(timeout=timeout, alive=lambda: proc.poll() is None)
        boot_info = wait_stage_up(br, timeout=timeout, press_title=True, alive=lambda: proc.poll() is None)
        say(f"{label}: boot done stage_up={boot_info['stage_up']} title_name_missing={boot_info['title_name_missing_seen']}")
        if boot_info["stage_up"]:
            ok_rd, boot_rd = br.safe_call("r_digest")
            if ok_rd:
                boot_info["boot_r_digest"] = boot_rd
            spec_map = {s.num: s for s in ALL_SCENARIOS}
            ctx_pass: dict[str, Any] = shared_ctx if shared_ctx is not None else {}
            ctx_pass["tp_slot"] = 0
            for num in scenario_nums:
                spec = spec_map[num]
                say(f"{label}: running scenario {num} ({spec.slug})")
                shot_path = os.path.join(out_dir, f"{spec.slug}_{label}.png")
                results[num] = spec.run_side(br, br, shot_path, ctx_pass)
        else:
            for num in scenario_nums:
                results[num] = {"_skipped": True, "_reason": f"not run: {label} did not reach stage_up"}
    finally:
        br.safe_call("pad.clear")
        br.close()
        stop_proc(proc)
    return boot_info, results


def run_world_pass(
    server_exe: str,
    world_exe: str,
    exefs: str,
    romfs: str,
    shader_cache: str,
    save_src: str,
    scratch_dir: str,
    srv_port: int,
    srv_bridge_port: int,
    cli_bridge_port: int,
    scenario_nums: list[int],
    out_dir: str,
    timeout: float,
    with_b2: bool = False,
    shared_ctx: dict[str, Any] | None = None,
) -> tuple[dict[str, Any], dict[str, Any], dict[int, dict[str, Any]]]:
    srv_world_dir = os.path.join(scratch_dir, "world_server")
    cli_save_dir = os.path.join(scratch_dir, "world_client_b")
    copy_save_scratch(save_src, srv_world_dir)
    os.makedirs(cli_save_dir, exist_ok=True)
    # Minimal server.toml so recompia-server boots cleanly on scratch port
    with open(os.path.join(srv_world_dir, "server.toml"), "w", encoding="utf-8", newline="\n") as f:
        f.write('world_name = "world-diff-scratch"\n')

    # Verify scratch-copy file integrity before launching (live import parity is checked via boot R digest after stage_up)
    solo_ref_dir = os.path.join(scratch_dir, "save_solo_a")
    scratch_copy = check_scratch_copy_parity(solo_ref_dir if os.path.isdir(solo_ref_dir) else save_src, srv_world_dir)

    srv_log = os.path.join(out_dir, "server.log")
    srv_env = base_env(srv_bridge_port, romfs, shader_cache, {
        "NXRT_PKP_WORLD_PAUSE_WHEN_EMPTY": "0",
        "NXRT_PKP_WORLD_AUTOSAVE_MINUTES": "0",
    })
    srv_proc = launch_proc(
        server_exe,
        ["--exefs", exefs, "--world", srv_world_dir, "--port", str(srv_port), "--log", srv_log],
        srv_env,
        os.path.join(out_dir, "server_stdout.log"),
    )
    srv_br = BridgeClient("server", srv_bridge_port)
    cli_proc: subprocess.Popen[bytes] | None = None
    cli_br = BridgeClient("world_b", cli_bridge_port)
    b2_proc: subprocess.Popen[bytes] | None = None
    b2_br: BridgeClient | None = None
    boot_b: dict[str, Any] = {}
    results: dict[int, dict[str, Any]] = {}
    try:
        srv_br.connect(timeout=timeout, alive=lambda: srv_proc.poll() is None)
        boot_srv = wait_stage_up(srv_br, timeout=timeout, press_title=False, alive=lambda: srv_proc.poll() is None)
        say(f"server: stage_up={boot_srv['stage_up']} area={boot_srv.get('last_status', {}).get('area')}")
        if not boot_srv["stage_up"]:
            raise BridgeError("recompia-server did not reach stage_up")
        ok_srd, srv_boot_rd = srv_br.safe_call("r_digest")
        boot_b["server_boot_r_digest"] = srv_boot_rd if ok_srd else {}
        # Freeze server clock, weather, and NPCs right at stage_up so NPCs stay at their exact initial save positions while client B boots.
        stabilize(srv_br, daytime=43200.0, weather_id=1, hold_npcs=True)

        # Launch world client B
        cli_log = os.path.join(out_dir, "world_b.log")
        cli_env = base_env(cli_bridge_port, romfs, shader_cache, {
            "NXRT_FS_SAVE_DIR": cli_save_dir,
            "NXRT_WORLD_WALL": "detect",  # detect-and-log during baseline so violations are counted instead of aborting report
        })
        cli_proc = launch_proc(
            world_exe,
            ["--exefs", exefs, "--connect", f"127.0.0.1:{srv_port}", "--log", cli_log],
            cli_env,
            os.path.join(out_dir, "world_b_stdout.log"),
        )
        cli_br.connect(timeout=timeout, alive=lambda: cli_proc.poll() is None)
        srv_boot_saved = boot_b.get("server_boot_r_digest", {})
        boot_b = wait_stage_up(cli_br, timeout=timeout, press_title=False, alive=lambda: cli_proc.poll() is None)
        boot_b["server_boot_r_digest"] = srv_boot_saved
        say(
            f"world_b: boot done stage_up={boot_b['stage_up']} "
            f"title_name_missing={boot_b['title_name_missing_seen']} stuck_on_title={boot_b['stuck_on_title']}"
        )

        # If stuck on title/name re-prompt on clean client, capture diagnostic title shot, then copy S00/SYDAT.BIN so
        # we can also run in-world scenarios in the same red baseline report (reproducing title re-prompt + in-world diffs together).
        if boot_b["stuck_on_title"] or not boot_b["stage_up"]:
            try:
                boot_b["title_shot"] = capture_shot(cli_br, os.path.join(out_dir, "world_b_title_reprompt.png"), bare=True)
            except Exception as exc:
                boot_b["title_shot_error"] = str(exc)
            # Relaunch world_b with S00 copied from save_src so in-world scenarios still produce side-by-side diffs
            cli_br.close()
            stop_proc(cli_proc)
            cli_proc = None
            copy_save_scratch(save_src, cli_save_dir)
            # Remove G00/CMNDAT & STGDAT from cli_save_dir so only S00 stays local (mirroring real client)
            acct_c = os.path.join(cli_save_dir, "account")
            if os.path.isdir(acct_c):
                for dp, _, fns in os.walk(acct_c):
                    if os.path.basename(dp).upper() == "G00":
                        for fn in fns:
                            if fn.upper() != "SCSHDAT.BIN":
                                os.remove(os.path.join(dp, fn))
            say("world_b: relaunching with local S00 to capture in-world scenario diffs after recording title re-prompt")
            cli_proc = launch_proc(
                world_exe,
                ["--exefs", exefs, "--connect", f"127.0.0.1:{srv_port}", "--log", os.path.join(out_dir, "world_b_inworld.log")],
                cli_env,
                os.path.join(out_dir, "world_b_inworld_stdout.log"),
            )
            cli_br = BridgeClient("world_b_inworld", cli_bridge_port)
            cli_br.connect(timeout=timeout, alive=lambda: cli_proc.poll() is None)
            boot_inworld = wait_stage_up(cli_br, timeout=timeout, press_title=False, alive=lambda: cli_proc.poll() is None)
            say(f"world_b_inworld: stage_up={boot_inworld['stage_up']} title_name_missing={boot_inworld['title_name_missing_seen']}")
            boot_b["inworld_fallback_stage_up"] = boot_inworld["stage_up"]
            boot_b["last_status"] = boot_inworld.get("last_status", boot_b.get("last_status", {}))

        # Optional 2nd client B2 for scenario 8 speaker-only isolation
        if with_b2 and boot_b["stage_up"] and 8 in scenario_nums:
            b2_dir = os.path.join(scratch_dir, "world_client_b2")
            os.makedirs(b2_dir, exist_ok=True)
            b2_port = cli_bridge_port + 1
            b2_env = base_env(b2_port, romfs, shader_cache, {"NXRT_FS_SAVE_DIR": b2_dir, "NXRT_WORLD_WALL": "detect"})
            b2_proc = launch_proc(
                world_exe,
                ["--exefs", exefs, "--connect", f"127.0.0.1:{srv_port}", "--log", os.path.join(out_dir, "world_b2.log")],
                b2_env,
                os.path.join(out_dir, "world_b2_stdout.log"),
            )
            b2_br = BridgeClient("world_b2", b2_port)
            b2_br.connect(timeout=timeout, alive=lambda: b2_proc.poll() is None)
            wait_stage_up(b2_br, timeout=timeout, press_title=False, alive=lambda: b2_proc.poll() is None)

        in_world = bool(boot_b["stage_up"] or boot_b.get("inworld_fallback_stage_up"))
        spec_map = {s.num: s for s in ALL_SCENARIOS}
        member = int(boot_b.get("last_status", {}).get("member", 1))
        if in_world:
            ctx_pass = dict(shared_ctx) if shared_ctx is not None else {}
            ctx_pass["tp_slot"] = max(0, member)
            ctx_pass["client_b2"] = b2_br
            for num in scenario_nums:
                spec = spec_map[num]
                say(f"world_b: running scenario {num} ({spec.slug})")
                shot_path = os.path.join(out_dir, f"{spec.slug}_world_b.png")
                results[num] = spec.run_side(cli_br, srv_br, shot_path, ctx_pass)
        else:
            say("world_b: target did not reach stage_up; marking scenarios not run")
            for num in scenario_nums:
                results[num] = {
                    "_skipped": True,
                    "_reason": "not run: target not in world (stage_up=False)",
                }
    finally:
        if b2_br is not None:
            b2_br.safe_call("pad.clear")
            b2_br.close()
        stop_proc(b2_proc)
        cli_br.safe_call("pad.clear")
        cli_br.close()
        stop_proc(cli_proc)
        srv_br.close()
        stop_proc(srv_proc)
    return scratch_copy, boot_b, results


def _read_identity_ini(cli_save_dir: str) -> dict[str, str]:
    path = os.path.join(cli_save_dir, "world_identity.ini")
    if not os.path.isfile(path):
        return {}
    out: dict[str, str] = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if "=" in line:
                k, v = line.split("=", 1)
                out[k.strip()] = v.strip()
    return out


def _parse_join_log(log_path: str) -> dict[str, Any]:
    info: dict[str, Any] = {"found": False, "slot": None, "name": "", "known": None}
    if not os.path.isfile(log_path):
        return info
    pat = re.compile(r"terminal: joined session [0-9a-fA-F]+ as slot (\d+) '([^']*)' \(known=([01]);")
    with open(log_path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = pat.search(line)
            if m:
                info = {"found": True, "slot": int(m.group(1)), "name": m.group(2), "known": int(m.group(3))}
    return info


def run_reconnect_pass(
    server_exe: str,
    world_exe: str,
    exefs: str,
    romfs: str,
    shader_cache: str,
    save_src: str,
    scratch_dir: str,
    srv_port: int,
    srv_bridge_port: int,
    cli_bridge_port: int,
    reconnects: int,
    out_dir: str,
    timeout: float,
) -> dict[str, Any]:
    srv_world_dir = os.path.join(scratch_dir, "world_server")
    cli_save_dir = os.path.join(scratch_dir, "world_client_clean")
    copy_save_scratch(save_src, srv_world_dir)
    if os.path.exists(cli_save_dir):
        shutil.rmtree(cli_save_dir)
    os.makedirs(cli_save_dir, exist_ok=True)
    with open(os.path.join(srv_world_dir, "server.toml"), "w", encoding="utf-8", newline="\n") as f:
        f.write('world_name = "world-diff-reconnect"\n')

    srv_log = os.path.join(out_dir, "server.log")
    srv_env = base_env(srv_bridge_port, romfs, shader_cache, {
        "NXRT_PKP_WORLD_PAUSE_WHEN_EMPTY": "0",
        "NXRT_PKP_WORLD_AUTOSAVE_MINUTES": "0",
    })
    srv_proc = launch_proc(
        server_exe,
        ["--exefs", exefs, "--world", srv_world_dir, "--port", str(srv_port), "--log", srv_log],
        srv_env,
        os.path.join(out_dir, "server_stdout.log"),
    )
    srv_br = BridgeClient("server", srv_bridge_port)
    attempts: list[dict[str, Any]] = []
    first_uuid = ""
    try:
        srv_br.connect(timeout=timeout, alive=lambda: srv_proc.poll() is None)
        boot_srv = wait_stage_up(srv_br, timeout=timeout, press_title=False, alive=lambda: srv_proc.poll() is None)
        say(f"server: stage_up={boot_srv['stage_up']} area={boot_srv.get('last_status', {}).get('area')}")
        if not boot_srv["stage_up"]:
            raise BridgeError("recompia-server did not reach stage_up")
        stabilize(srv_br, daytime=43200.0, weather_id=1, hold_npcs=True)

        for idx in range(1, reconnects + 1):
            cli_log = os.path.join(out_dir, f"world_c{idx}.log")
            cli_env = base_env(cli_bridge_port, romfs, shader_cache, {
                "NXRT_FS_SAVE_DIR": cli_save_dir,
                "NXRT_WORLD_WALL": "detect",
            })
            say(f"=== Reconnect {idx}/{reconnects} (empty-origin cli_save_dir) ===")
            cli_proc = launch_proc(
                world_exe,
                ["--exefs", exefs, "--connect", f"127.0.0.1:{srv_port}", "--log", cli_log],
                cli_env,
                os.path.join(out_dir, f"world_c{idx}_stdout.log"),
            )
            cli_br = BridgeClient(f"world_c{idx}", cli_bridge_port)
            rec: dict[str, Any] = {"attempt": idx, "failures": []}
            try:
                cli_br.connect(timeout=timeout, alive=lambda: cli_proc.poll() is None)
                boot = wait_stage_up(cli_br, timeout=timeout, press_title=False, alive=lambda: cli_proc.poll() is None)
                rec["boot"] = boot
                if boot["stage_up"]:
                    # Let the world settle a handful of frames, then probe wall, npcs, pos, and screenshot
                    time.sleep(1.5)
                    ok_w, wall = cli_br.safe_call("wall.violations")
                    ok_n, npcs = cli_br.safe_call("npcs")
                    ok_p, pos = cli_br.safe_call("pos")
                    rec["wall"] = wall if ok_w else {"_error": wall}
                    rec["npcs"] = npcs if ok_n else {"_error": npcs}
                    rec["pos"] = pos if ok_p else {"_error": pos}
                    try:
                        rec["shot"] = capture_shot(cli_br, os.path.join(out_dir, f"reconnect_{idx}.png"), bare=True)
                    except Exception as exc:
                        rec["shot_error"] = str(exc)
                else:
                    say(f"reconnect {idx}: boot diagnostic status={boot.get('last_status')} ui={boot.get('last_ui')}")
                    try:
                        rec["shot"] = capture_shot(cli_br, os.path.join(out_dir, f"reconnect_{idx}_fail.png"), bare=True)
                    except Exception as exc:
                        rec["shot_error"] = str(exc)
            finally:
                cli_br.safe_call("pad.clear")
                cli_br.close()
                stop_proc(cli_proc)

            ident = _read_identity_ini(cli_save_dir)
            join_info = _parse_join_log(cli_log)
            rec["identity_ini"] = ident
            rec["join_log"] = join_info
            # Wait briefly so the server releases the disconnected link before the next connect
            time.sleep(1.0)

            boot = rec.get("boot", {})
            if not boot.get("stage_up"):
                rec["failures"].append("did not reach stage_up")
            if boot.get("title_name_missing_seen"):
                rec["failures"].append("title_name_missing_seen=true")
            if boot.get("stuck_on_title"):
                rec["failures"].append("stuck_on_title=true")
            uuid_val = ident.get("uuid", "")
            if not re.fullmatch(r"[0-9a-f]{32}", uuid_val):
                rec["failures"].append(f"invalid or missing world_identity.ini uuid ({uuid_val!r})")
            elif idx == 1:
                first_uuid = uuid_val
            elif uuid_val != first_uuid:
                rec["failures"].append(f"UUID changed across reconnect ({first_uuid} -> {uuid_val})")
            expected_known = 0 if idx == 1 else 1
            if not join_info.get("found"):
                rec["failures"].append("missing join handshake line in client log")
            elif join_info.get("known") != expected_known:
                rec["failures"].append(f"expected known={expected_known}, got known={join_info.get('known')}")
            wall = rec.get("wall")
            if not isinstance(wall, dict) or "_error" in wall:
                rec["failures"].append(f"wall.violations failed: {wall}")
            else:
                if wall.get("logic_wall_instrumented") is not True:
                    rec["failures"].append("logic_wall_instrumented != true")
                if int(wall.get("write_violations", 1)) != 0 or int(wall.get("logic_violations", 1)) != 0:
                    rec["failures"].append(f"wall violations: write={wall.get('write_violations')}, logic={wall.get('logic_violations')}")
            npcs = rec.get("npcs")
            if isinstance(npcs, dict) and "_error" not in npcs:
                cnt = int(npcs.get("count", 0))
                drawn = int(npcs.get("drawn_count", 0))
                if cnt > 0 and drawn != cnt:
                    rec["failures"].append(f"NPC drawn_count mismatch ({drawn}/{cnt})")
            rec["passed"] = len(rec["failures"]) == 0
            say(
                f"reconnect {idx}: {'PASS' if rec['passed'] else 'FAIL'} "
                f"stage_up={boot.get('stage_up')} title_name_missing={boot.get('title_name_missing_seen')} "
                f"uuid={uuid_val[:8]} known={join_info.get('known')} "
                f"npcs={rec.get('npcs', {}).get('drawn_count')}/{rec.get('npcs', {}).get('count')} "
                f"wall={rec.get('wall', {}).get('write_violations')}/{rec.get('wall', {}).get('logic_violations')}"
            )
            attempts.append(rec)

        players_txt = os.path.join(srv_world_dir, "world-server", "players.txt")
        players_has_uuid = False
        if first_uuid and os.path.isfile(players_txt):
            with open(players_txt, encoding="utf-8", errors="replace") as f:
                players_has_uuid = first_uuid in f.read()
    finally:
        srv_br.close()
        stop_proc(srv_proc)

    return {
        "uuid": first_uuid,
        "players_txt_has_uuid": players_has_uuid,
        "attempts": attempts,
        "overall_passed": bool(attempts) and players_has_uuid and all(a["passed"] for a in attempts),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Recompia World 1-to-1 differential test harness")
    ap.add_argument("--mode", choices=("noise-floor", "diff", "reconnect"), required=True)
    ap.add_argument("--save", required=True, help="Source save folder (read-only; copied to scratch)")
    ap.add_argument("--scenarios", default="7,4,8", help="Comma-separated scenario numbers or 'all'")
    ap.add_argument("--reconnects", type=int, default=3, help="Number of consecutive clean-client connects in --mode reconnect")
    ap.add_argument("--out", default="", help="Output report directory (default under work/world-diff/<run>)")
    ap.add_argument("--noise-floor", default="", help="Path to calibrated noise_floor.json")
    ap.add_argument("--solo-exe", default=DEFAULT_SOLO_EXE)
    ap.add_argument("--world-exe", default=DEFAULT_WORLD_EXE)
    ap.add_argument("--server-exe", default=DEFAULT_SERVER_EXE)
    ap.add_argument("--exefs", default=DEFAULT_EXEFS)
    ap.add_argument("--romfs", default=DEFAULT_ROMFS)
    ap.add_argument("--shader-cache", default=DEFAULT_SHADER_CACHE)
    ap.add_argument("--timeout", type=float, default=180.0)
    ap.add_argument("--with-b2", action="store_true", help="Spawn 2nd client for scenario 8 speaker-only isolation")
    ap.add_argument("--strict-pixels", action="store_true", help="Also fail diff mode on pixel MAE/pct thresholds (default: gameplay/UI/wall gate)")
    args = ap.parse_args()

    scenario_nums = parse_scenarios(args.scenarios)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    out_dir = args.out or os.path.join(DEFAULT_WORK_DIR, f"{args.mode}-{stamp}")
    scratch_dir = os.path.join(out_dir, "scratch")
    os.makedirs(out_dir, exist_ok=True)
    os.makedirs(scratch_dir, exist_ok=True)

    mae_limit, pct_limit = 6.0, 5.0
    if args.noise_floor and os.path.isfile(args.noise_floor):
        with open(args.noise_floor, encoding="utf-8") as f:
            nf = json.load(f)
        mae_limit = float(nf.get("mae_limit", mae_limit))
        pct_limit = float(nf.get("pct_limit", pct_limit))

    spec_map = {s.num: s for s in ALL_SCENARIOS}

    if args.mode == "noise-floor":
        say("=== Running Solo A1 ===")
        boot_a, res_a = run_solo_pass("solo_a1", args.solo_exe, args.exefs, args.romfs, args.shader_cache, args.save, scratch_dir, 47711, scenario_nums, out_dir, args.timeout)
        say("=== Running Solo A2 ===")
        boot_b, res_b = run_solo_pass("solo_a2", args.solo_exe, args.exefs, args.romfs, args.shader_cache, args.save, scratch_dir, 47712, scenario_nums, out_dir, args.timeout)
        evals = [
            evaluate_scenario(spec_map[n], res_a.get(n, {}), res_b.get(n, {}), out_dir, mae_limit, pct_limit, noise_floor_mode=True)
            for n in scenario_nums
        ]
        max_mae = max((float(e["img_metrics"].get("mae", 0.0)) for e in evals), default=0.0)
        max_pct = max((float(e["img_metrics"].get("pct_diff_over_12", 0.0)) for e in evals), default=0.0)
        # Calibrate noise floor with comfortable headroom above observed solo-vs-solo jitter
        nf_out = {
            "observed_max_mae": round(max_mae, 3),
            "observed_max_pct_diff_over_12": round(max_pct, 3),
            "mae_limit": round(max(4.0, max_mae * 2.0 + 1.5), 3),
            "pct_limit": round(max(3.0, max_pct * 2.0 + 1.5), 3),
            "scenarios": scenario_nums,
            "timestamp": stamp,
        }
        nf_path = os.path.join(out_dir, "noise_floor.json")
        with open(nf_path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(nf_out, f, indent=2)
        report_data = {
            "mode": "noise-floor",
            "timestamp": stamp,
            "save_source": args.save,
            "reference_stabilized": {"time_frozen": True, "weather_locked": True, "npc_hold": True},
            "noise_floor": nf_out,
            "boot_solo": boot_a,
            "boot_world": boot_b,
            "import_parity": check_boot_import_parity(boot_a.get("boot_r_digest"), boot_b.get("boot_r_digest")),
            "scratch_copy": {"ok": True, "files": []},
            "total_wall_violations": 0,
            "passed_count": sum(1 for e in evals if e["passed"]),
            "total_count": len(evals),
            "overall_passed": all(e["passed"] for e in evals) and max_mae <= 8.0 and max_pct <= 15.0,
            "scenarios": evals,
        }
        html_path = write_html_report(os.path.join(out_dir, "report.html"), report_data)
        with open(os.path.join(out_dir, "results.json"), "w", encoding="utf-8", newline="\n") as f:
            json.dump(report_data, f, indent=2)
        say(f"Noise floor calibrated: max_mae={max_mae:.3f}, max_pct={max_pct:.3f}% -> limits ({nf_out['mae_limit']}, {nf_out['pct_limit']}%)")
        say(f"Report: {html_path}")
        return 0 if report_data["overall_passed"] else 1

    if args.mode == "reconnect":
        rc = run_reconnect_pass(
            args.server_exe,
            args.world_exe,
            args.exefs,
            args.romfs,
            args.shader_cache,
            args.save,
            scratch_dir,
            47641,
            47731,
            47732,
            max(1, args.reconnects),
            out_dir,
            args.timeout,
        )
        attempts = rc["attempts"]
        total_wall = max(
            (int(a.get("wall", {}).get("write_violations", 0)) + int(a.get("wall", {}).get("logic_violations", 0)) for a in attempts if isinstance(a.get("wall"), dict)),
            default=0,
        )
        report_data = {
            "mode": "reconnect",
            "timestamp": stamp,
            "save_source": args.save,
            "reconnect": rc,
            "total_wall_violations": total_wall,
            "passed_count": sum(1 for a in attempts if a["passed"]),
            "total_count": len(attempts),
            "overall_passed": rc["overall_passed"],
            "scenarios": [],
        }
        html_path = write_html_report(os.path.join(out_dir, "report.html"), report_data)
        with open(os.path.join(out_dir, "results.json"), "w", encoding="utf-8", newline="\n") as f:
            json.dump(report_data, f, indent=2)
        say(f"Reconnect result: {'PASS' if rc['overall_passed'] else 'FAIL'} ({report_data['passed_count']}/{report_data['total_count']}, uuid={rc['uuid']}, players_txt={rc['players_txt_has_uuid']})")
        say(f"Report: {html_path}")
        return 0 if rc["overall_passed"] else 1

    # mode == "diff"
    shared_ctx: dict[str, Any] = {}
    say("=== Running Solo A ===")
    boot_a, res_a = run_solo_pass("solo_a", args.solo_exe, args.exefs, args.romfs, args.shader_cache, args.save, scratch_dir, 47721, scenario_nums, out_dir, args.timeout, shared_ctx=shared_ctx)
    say("=== Running Server + World Client B ===")
    scratch_copy, boot_b, res_b = run_world_pass(
        args.server_exe,
        args.world_exe,
        args.exefs,
        args.romfs,
        args.shader_cache,
        args.save,
        scratch_dir,
        47640,
        47722,
        47723,
        scenario_nums,
        out_dir,
        args.timeout,
        with_b2=args.with_b2,
        shared_ctx=shared_ctx,
    )
    imp_parity = check_boot_import_parity(boot_a.get("boot_r_digest"), boot_b.get("server_boot_r_digest"))
    evals = [
        evaluate_scenario(
            spec_map[n],
            res_a.get(n, {}),
            res_b.get(n, {}),
            out_dir,
            mae_limit,
            pct_limit,
            noise_floor_mode=False,
            strict_pixels=args.strict_pixels,
        )
        for n in scenario_nums
    ]
    total_wall = max(
        (int(e["world"].get("wall", {}).get("write_violations", 0)) + int(e["world"].get("wall", {}).get("logic_violations", 0)) for e in evals),
        default=0,
    )
    overall_ok = (
        boot_a.get("stage_up", False)
        and boot_b.get("stage_up", False)
        and not boot_b.get("title_name_missing_seen", False)
        and not boot_b.get("stuck_on_title", False)
        and scratch_copy.get("ok", False)
        and imp_parity.get("ok", False)
        and total_wall == 0
        and all(e["passed"] for e in evals)
    )
    report_data = {
        "mode": "diff",
        "timestamp": stamp,
        "save_source": args.save,
        "reference_stabilized": {"time_frozen": True, "weather_locked": True, "npc_hold": True},
        "noise_floor": {"mae_limit": mae_limit, "pct_limit": pct_limit},
        "boot_solo": boot_a,
        "boot_world": boot_b,
        "import_parity": imp_parity,
        "scratch_copy": scratch_copy,
        "total_wall_violations": total_wall,
        "passed_count": sum(1 for e in evals if e["passed"]),
        "total_count": len(evals),
        "overall_passed": overall_ok,
        "scenarios": evals,
    }
    html_path = write_html_report(os.path.join(out_dir, "report.html"), report_data)
    with open(os.path.join(out_dir, "results.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(report_data, f, indent=2)
    say(f"Diff result: {'PASS' if overall_ok else 'FAIL'} ({report_data['passed_count']}/{report_data['total_count']} passed, wall_violations={total_wall})")
    say(f"Report: {html_path}")
    return 0 if overall_ok else 1


if __name__ == "__main__":
    sys.exit(main())
