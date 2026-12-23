#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Save import-parity and per-domain R digest comparison between solo pkp.exe, recompia-server, and recompia-world."""
from __future__ import annotations

import hashlib
import os
from typing import Any


def _sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def _find_save_bins(save_root: str) -> dict[str, tuple[int, str]]:
    """Collects relative paths under account/*/(G00|S00)/*.BIN -> (size, sha256)."""
    out: dict[str, tuple[int, str]] = {}
    acct = os.path.join(save_root, "account")
    if not os.path.isdir(acct):
        return out
    for dirpath, _, filenames in os.walk(acct):
        for fn in filenames:
            if not fn.upper().endswith(".BIN"):
                continue
            full = os.path.join(dirpath, fn)
            rel = os.path.relpath(full, acct).replace("\\", "/")
            # Normalize account UID folder to <uid>/... so solo & server saves with different UIDs compare cleanly
            parts = rel.split("/", 1)
            norm = parts[1] if len(parts) == 2 else rel
            out[norm] = (os.path.getsize(full), _sha256_file(full))
    return out


def check_scratch_copy_parity(solo_save_dir: str, server_world_dir: str) -> dict[str, Any]:
    solo_bins = _find_save_bins(solo_save_dir)
    srv_bins = _find_save_bins(server_world_dir)
    rows: list[dict[str, Any]] = []
    all_keys = sorted(set(solo_bins) | set(srv_bins))
    mismatches = 0
    for k in all_keys:
        sa = solo_bins.get(k)
        sb = srv_bins.get(k)
        # S00/SYDAT.BIN is per-client local settings; G00/SCSHDAT.BIN is local photo album
        is_world_file = k.upper().startswith("G00/CMNDAT") or k.upper().startswith("G00/STGDAT")
        match = (sa is not None and sb is not None and sa == sb)
        if is_world_file and not match:
            mismatches += 1
        rows.append({
            "file": k,
            "world_file": is_world_file,
            "solo_size": sa[0] if sa else 0,
            "server_size": sb[0] if sb else 0,
            "solo_sha": sa[1][:16] if sa else "missing",
            "server_sha": sb[1][:16] if sb else "missing",
            "match": match,
        })
    return {
        "ok": mismatches == 0 and len(rows) > 0,
        "world_mismatches": mismatches,
        "files": rows,
    }


def check_boot_import_parity(
    solo_boot_digest: dict[str, Any] | None,
    server_boot_digest: dict[str, Any] | None,
) -> dict[str, Any]:
    """Compares live loaded R digests right after stage_up (before any scenarios) between Solo A and recompia-server."""
    sd = (solo_boot_digest or {}).get("domains", {})
    vd = (server_boot_digest or {}).get("domains", {})
    names = sorted(set(sd) | set(vd))
    rows: list[dict[str, Any]] = []
    diffs: list[str] = []
    for name in names:
        a = sd.get(name, "-")
        s = vd.get(name, "-")
        eq = (a == s and a != "-" and a != "0000000000000000")
        if not eq:
            diffs.append(name)
        rows.append({"domain": name, "solo": a, "server": s, "match": eq})
    return {
        "ok": len(diffs) == 0 and len(rows) > 0,
        "diff_count": len(diffs),
        "diff_domains": diffs,
        "rows": rows,
    }


def compare_r_digests(
    solo_digest: dict[str, Any] | None,
    server_digest: dict[str, Any] | None,
    client_digest: dict[str, Any] | None,
) -> dict[str, Any]:
    sd = (solo_digest or {}).get("domains", {})
    vd = (server_digest or {}).get("domains", {})
    cd = (client_digest or {}).get("domains", {})
    names = sorted(set(sd) | set(vd) | set(cd))
    rows: list[dict[str, Any]] = []
    diffs: list[str] = []
    for name in names:
        a = sd.get(name, "-")
        s = vd.get(name, "-")
        b = cd.get(name, "-")
        # If server_digest is absent (solo-vs-solo noise-floor run), compare solo vs client (solo B)
        if server_digest is None:
            eq = (a == b and a != "-" and a != "0000000000000000")
        else:
            eq = (a == s == b and a != "-" and a != "0000000000000000")
        if not eq:
            diffs.append(name)
        rows.append({"domain": name, "solo": a, "server": s, "client": b, "match": eq})
    return {
        "ok": len(diffs) == 0 and len(rows) > 0,
        "diff_count": len(diffs),
        "diff_domains": diffs,
        "rows": rows,
    }
