#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""HTML side-by-side differential report generator for tools/world-diff/."""
from __future__ import annotations

import html
import os
from typing import Any


def _esc(val: Any) -> str:
    return html.escape(str(val))


def write_html_report(report_path: str, data: dict[str, Any]) -> str:
    out_dir = os.path.dirname(os.path.abspath(report_path))
    mode = data.get("mode", "diff")
    passed = bool(data.get("overall_passed", False))
    banner_cls = "pass" if passed else "fail"
    if mode == "noise-floor":
        banner_txt = "NOISE FLOOR CALIBRATED" if passed else "FAIL (NOISE FLOOR)"
    elif mode == "reconnect":
        banner_txt = "RECONNECT IDENTITY PASS" if passed else "FAIL (RECONNECT IDENTITY)"
    else:
        banner_txt = "PASS" if passed else "FAIL (RED BASELINE)"

    parts: list[str] = [
        "<!doctype html><html lang='en'><head><meta charset='utf-8'>",
        f"<title>Recompia World 1-to-1 Diff Report ({_esc(mode)})</title>",
        "<style>",
        "body{font-family:system-ui,Segoe UI,sans-serif;background:#11161d;color:#e6edf3;margin:0;padding:24px;}",
        "h1,h2,h3{margin:0 0 12px 0;} .meta{color:#8b949e;margin-bottom:16px;font-size:14px;}",
        ".banner{padding:14px 18px;border-radius:8px;font-weight:700;font-size:18px;margin-bottom:20px;}",
        ".banner.pass{background:#123524;border:1px solid #2ea043;color:#7ee787;}",
        ".banner.fail{background:#3d161b;border:1px solid #f85149;color:#ffa198;}",
        ".card{background:#161b22;border:1px solid #30363d;border-radius:10px;padding:16px;margin-bottom:18px;}",
        ".card.fail{border-color:#da3633;} .card.pass{border-color:#238636;}",
        ".badge{display:inline-block;padding:2px 8px;border-radius:12px;font-size:12px;font-weight:700;margin-left:8px;}",
        ".badge.pass{background:#238636;color:#fff;} .badge.fail{background:#da3633;color:#fff;}",
        "table{width:100%;border-collapse:collapse;margin:10px 0;font-size:13px;}",
        "th,td{border:1px solid #30363d;padding:6px 8px;text-align:left;} th{background:#21262d;}",
        "tr.bad td{background:#2d1519;} ul.errs{color:#ffa198;margin:8px 0;padding-left:20px;}",
        ".shot{max-width:100%;border:1px solid #30363d;border-radius:6px;margin-top:8px;}",
        ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(240px,1fr));gap:12px;margin-bottom:16px;}",
        ".kpi{background:#0d1117;border:1px solid #30363d;border-radius:8px;padding:12px;}",
        ".kpi .k{font-size:12px;color:#8b949e;} .kpi .v{font-size:20px;font-weight:700;margin-top:4px;}",
        "code{background:#21262d;padding:1px 5px;border-radius:4px;font-size:12px;}",
        "</style></head><body>",
        f"<h1>Recompia World 1-to-1 Differential Report</h1>",
        f"<div class='meta'>Mode: <code>{_esc(mode)}</code> | Timestamp: <code>{_esc(data.get('timestamp'))}</code> | "
        f"Save: <code>{_esc(data.get('save_source'))}</code></div>",
        f"<div class='banner {banner_cls}'>{_esc(banner_txt)} — "
        f"{data.get('passed_count', 0)}/{data.get('total_count', 0)} scenarios passed</div>",
    ]

    nf = data.get("noise_floor", {})
    boot_b = data.get("boot_world", {})
    imp = data.get("import_parity", {})
    sc_copy = data.get("scratch_copy", {})
    ref_stab = data.get("reference_stabilized")
    if ref_stab:
        parts.append(
            "<div class='meta'>Reference stabilization (applied to both Solo A and Server): "
            f"<code>time_frozen={_esc(ref_stab.get('time_frozen'))}</code>, "
            f"<code>weather_locked={_esc(ref_stab.get('weather_locked'))}</code>, "
            f"<code>npc_hold={_esc(ref_stab.get('npc_hold'))}</code></div>"
        )
    parts.append("<div class='grid'>")
    parts.append(f"<div class='kpi'><div class='k'>Noise Floor Thresholds</div><div class='v'>MAE &le; {_esc(nf.get('mae_limit', '-'))} / Diff &le; {_esc(nf.get('pct_limit', '-'))}%</div></div>")
    parts.append(f"<div class='kpi'><div class='k'>Boot Import Parity (Solo R vs Server R)</div><div class='v'>{'PASS' if imp.get('ok') else 'FAIL' if imp else 'N/A'}</div></div>")
    parts.append(f"<div class='kpi'><div class='k'>Target Title Name Re-Prompt</div><div class='v'>{'REPRODUCED' if boot_b.get('title_name_missing_seen') or boot_b.get('stuck_on_title') else 'NONE'}</div></div>")
    parts.append(f"<div class='kpi'><div class='k'>Total Wall Violations</div><div class='v'>{_esc(data.get('total_wall_violations', 0))}</div></div>")
    parts.append("</div>")

    # Boot / Identity & Import Parity section
    parts.append("<div class='card'><h2>Boot, Identity &amp; Import Parity</h2>")
    boot_a = data.get("boot_solo", {})
    parts.append("<table><tr><th>Side</th><th>Stage Up</th><th>Title Seen</th><th>title_name_missing</th><th>Stuck on Title</th></tr>")
    for label, b in (("Solo A", boot_a), ("Target B", boot_b)):
        bad = " class='bad'" if (b.get("title_name_missing_seen") or b.get("stuck_on_title") or not b.get("stage_up")) else ""
        parts.append(
            f"<tr{bad}><td>{_esc(label)}</td><td>{_esc(b.get('stage_up'))}</td><td>{_esc(b.get('title_screen_seen'))}</td>"
            f"<td>{_esc(b.get('title_name_missing_seen'))}</td><td>{_esc(b.get('stuck_on_title'))}</td></tr>"
        )
    parts.append("</table>")
    if boot_b.get("title_shot") and os.path.exists(boot_b["title_shot"]):
        rel = os.path.relpath(boot_b["title_shot"], out_dir).replace("\\", "/")
        parts.append(f"<div><strong>Target Title / Name-Prompt Capture:</strong><br><img class='shot' src='{_esc(rel)}'></div>")
    if imp and imp.get("rows"):
        parts.append(
            f"<h3>Live Boot Import Parity (Solo R vs Server R after stage_up): "
            f"{'ALL MATCH' if imp.get('ok') else str(imp.get('diff_count')) + ' domain mismatches'}</h3>"
        )
        bad_imp = [r for r in imp["rows"] if not r["match"]]
        if bad_imp:
            parts.append("<table><tr><th>Domain</th><th>Solo Boot R</th><th>Server Boot R</th></tr>")
            for r in bad_imp:
                parts.append(f"<tr class='bad'><td>{_esc(r['domain'])}</td><td><code>{_esc(r['solo'])}</code></td><td><code>{_esc(r['server'])}</code></td></tr>")
            parts.append("</table>")
    if sc_copy and sc_copy.get("files"):
        parts.append("<h3>Scratch Save Copy Integrity</h3><table><tr><th>File</th><th>World File</th><th>Solo Size / SHA</th><th>Server Size / SHA</th><th>Match</th></tr>")
        for r in sc_copy["files"]:
            cls = "" if (r["match"] or not r["world_file"]) else " class='bad'"
            parts.append(
                f"<tr{cls}><td><code>{_esc(r['file'])}</code></td><td>{_esc(r['world_file'])}</td>"
                f"<td>{_esc(r['solo_size'])} / <code>{_esc(r['solo_sha'])}</code></td>"
                f"<td>{_esc(r['server_size'])} / <code>{_esc(r['server_sha'])}</code></td>"
                f"<td>{_esc(r['match'])}</td></tr>"
            )
        parts.append("</table>")
    parts.append("</div>")

    # Reconnect mode summary table
    rc = data.get("reconnect")
    if isinstance(rc, dict):
        parts.append("<div class='card'><h2>Clean-Client Reconnect Persistence</h2>")
        parts.append(
            f"<div class='meta'>UUID: <code>{_esc(rc.get('uuid', '-'))}</code> | "
            f"Server players.txt recorded UUID: <code>{_esc(rc.get('players_txt_has_uuid'))}</code></div>"
        )
        parts.append("<table><tr><th>Connect #</th><th>Stage Up</th><th>title_name_missing</th><th>Known</th><th>UUID</th><th>NPCs Drawn</th><th>Wall (W/L)</th><th>Status</th></tr>")
        for a in rc.get("attempts", []):
            boot = a.get("boot", {})
            jl = a.get("join_log", {})
            ident = a.get("identity_ini", {})
            npcs = a.get("npcs", {})
            wall = a.get("wall", {})
            cls = "" if a.get("passed") else " class='bad'"
            parts.append(
                f"<tr{cls}><td>{_esc(a.get('attempt'))}</td><td>{_esc(boot.get('stage_up'))}</td>"
                f"<td>{_esc(boot.get('title_name_missing_seen'))}</td><td>{_esc(jl.get('known'))}</td>"
                f"<td><code>{_esc(ident.get('uuid', '-'))}</code></td>"
                f"<td>{_esc(npcs.get('drawn_count', '-'))}/{_esc(npcs.get('count', '-'))}</td>"
                f"<td>{_esc(wall.get('write_violations', '-'))}/{_esc(wall.get('logic_violations', '-'))}</td>"
                f"<td>{'PASS' if a.get('passed') else _esc('; '.join(a.get('failures', [])))}</td></tr>"
            )
        parts.append("</table></div>")

    # Per-scenario cards
    for sc in data.get("scenarios", []):
        skipped = bool(sc.get("skipped", False))
        scls = "pass" if sc["passed"] else "fail"
        btxt = "PASS" if sc["passed"] else ("NOT RUN" if skipped else "FAIL")
        parts.append(f"<div class='card {scls}'><h2>Scenario {sc['num']}: {_esc(sc['title'])}"
                     f"<span class='badge {scls}'>{btxt}</span></h2>")
        if sc["failures"]:
            parts.append("<ul class='errs'>" + "".join(f"<li>{_esc(f)}</li>" for f in sc["failures"]) + "</ul>")
        if skipped:
            parts.append("</div>")
            continue
        im = sc.get("img_metrics", {})
        if im:
            parts.append(
                f"<div class='meta'>Image diff: MAE=<code>{_esc(im.get('mae'))}</code>, "
                f"RMSE=<code>{_esc(im.get('rmse'))}</code>, Diff&gt;12=<code>{_esc(im.get('pct_diff_over_12'))}%</code>, "
                f"Luma A/B=<code>{_esc(im.get('mean_luma_a'))} / {_esc(im.get('mean_luma_b'))}</code></div>"
            )
            comp = im.get("composite", "")
            if comp and os.path.exists(comp):
                rel = os.path.relpath(comp, out_dir).replace("\\", "/")
                parts.append(f"<div><strong>Side-by-Side [Solo A | Target B | 4x Diff Heatmap]:</strong><br><img class='shot' src='{_esc(rel)}'></div>")

        # Structural probe summary table
        sa, sb = sc["solo"], sc["world"]
        parts.append("<table><tr><th>Probe</th><th>Solo A</th><th>Target B</th></tr>")
        def fmt_pos(d: dict[str, Any]) -> str:
            p = d.get("pos", {})
            return f"area={p.get('area')} ({p.get('x')}, {p.get('y')}, {p.get('z')}) yaw={p.get('yaw')} daytime={p.get('daytime')} weather={p.get('weather')}"
        def fmt_npcs(d: dict[str, Any]) -> str:
            n = d.get("npcs", {})
            return f"count={n.get('count')} drawn={n.get('drawn_count')}"
        def fmt_ui(d: dict[str, Any]) -> str:
            u = d.get("ui", {})
            return f"kind={u.get('kind')} cls={u.get('cls')} name_missing={u.get('title_name_missing')} terminal_ui={u.get('terminal_ui')}"
        def fmt_talk(d: dict[str, Any]) -> str:
            t = d.get("talk", {})
            return f"native_up={t.get('native_win_up')} native_screen={t.get('native_talk_screen')} terminal={t.get('terminal_talk')}"
        def fmt_bag(d: dict[str, Any]) -> str:
            b = d.get("bag", {})
            return f"money={b.get('money')} used={b.get('used')} sel={b.get('selected_slot')}"
        def fmt_wall(d: dict[str, Any]) -> str:
            w = d.get("wall", {})
            return f"armed={w.get('armed')} write={w.get('write_violations')} logic={w.get('logic_violations')}"
        for pname, fn in (("pos", fmt_pos), ("npcs", fmt_npcs), ("ui.screen", fmt_ui), ("talk.text", fmt_talk), ("bag", fmt_bag), ("wall.violations", fmt_wall)):
            va, vb = fn(sa), fn(sb)
            cls = "" if va == vb or pname == "wall.violations" else " class='bad'"
            parts.append(f"<tr{cls}><td><code>{pname}</code></td><td><code>{_esc(va)}</code></td><td><code>{_esc(vb)}</code></td></tr>")
        parts.append("</table>")

        # Domain R digest table (only show mismatched domains + overall count to keep report readable)
        rcmp = sc.get("r_digest_cmp", {})
        parts.append(f"<div class='meta'>R Digests: {'ALL MATCH' if rcmp.get('ok') else str(rcmp.get('diff_count')) + ' domain mismatches'}</div>")
        bad_rows = [r for r in rcmp.get("rows", []) if not r["match"]]
        if bad_rows:
            parts.append("<table><tr><th>Domain</th><th>Solo R</th><th>Server R</th><th>Client R</th></tr>")
            for r in bad_rows:
                parts.append(
                    f"<tr class='bad'><td>{_esc(r['domain'])}</td><td><code>{_esc(r['solo'])}</code></td>"
                    f"<td><code>{_esc(r['server'])}</code></td><td><code>{_esc(r['client'])}</code></td></tr>"
                )
            parts.append("</table>")
        parts.append("</div>")

    parts.append("</body></html>")
    os.makedirs(out_dir, exist_ok=True)
    with open(report_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(parts))
    return report_path
