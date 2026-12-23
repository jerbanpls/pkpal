#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Loopback JSON-RPC client for kTestBridgeFeature across pkp.exe, recompia-world, and recompia-server."""
from __future__ import annotations

import json
import os
import socket
import time
from typing import Any, Callable


class BridgeError(RuntimeError):
    pass


class BridgeClient:
    def __init__(self, name: str, port: int, host: str = "127.0.0.1") -> None:
        self.name = name
        self.host = host
        self.port = port
        self.sock: socket.socket | None = None
        self.buf = b""
        self.next_id = 0

    def connect(self, timeout: float = 120.0, alive: Callable[[], bool] | None = None) -> None:
        deadline = time.time() + timeout
        last_err: Exception | None = None
        while time.time() < deadline:
            if alive is not None and not alive():
                raise BridgeError(f"{self.name}: process exited before bridge port {self.port} opened")
            try:
                s = socket.create_connection((self.host, self.port), timeout=5.0)
                s.settimeout(30.0)
                self.sock = s
                return
            except OSError as exc:
                last_err = exc
                time.sleep(0.5)
        raise BridgeError(f"{self.name}: bridge on {self.host}:{self.port} timed out after {timeout:.0f}s ({last_err})")

    def close(self) -> None:
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None

    def call(self, method: str, **params: Any) -> dict[str, Any]:
        if self.sock is None:
            raise BridgeError(f"{self.name}: not connected")
        self.next_id += 1
        payload = {"id": self.next_id, "method": method, **params}
        raw = (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")
        self.sock.sendall(raw)
        while b"\n" not in self.buf:
            chunk = self.sock.recv(1 << 20)
            if not chunk:
                raise BridgeError(f"{self.name}: bridge closed during {method}")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        reply = json.loads(line.decode("utf-8"))
        if not reply.get("ok"):
            raise BridgeError(f"{self.name}: {method} refused: {reply.get('error')}")
        return reply["result"]

    def safe_call(self, method: str, **params: Any) -> tuple[bool, Any]:
        try:
            return True, self.call(method, **params)
        except Exception as exc:
            return False, str(exc)


def wait_frames(bridge: BridgeClient, count: int, timeout: float = 15.0) -> int:
    """Waits until the target advances by at least `count` rendered frames (via ping's frame counter)."""
    ok0, r0 = bridge.safe_call("ping")
    start_frame = int(r0.get("frame", 0)) if ok0 and isinstance(r0, dict) else 0
    target = start_frame + max(1, count)
    deadline = time.time() + timeout
    cur = start_frame
    while time.time() < deadline:
        ok, r = bridge.safe_call("ping")
        if ok and isinstance(r, dict):
            cur = int(r.get("frame", cur))
            if cur >= target:
                return cur - start_frame
        time.sleep(0.03)
    return cur - start_frame


def capture_shot(bridge: BridgeClient, png_path: str, bare: bool = True, timeout: float = 20.0) -> str:
    abs_path = os.path.abspath(png_path)
    os.makedirs(os.path.dirname(abs_path), exist_ok=True)
    if os.path.exists(abs_path):
        os.remove(abs_path)
    bridge.call("shot", path=abs_path, bare=bare)
    deadline = time.time() + timeout
    last_size = -1
    stable = 0
    while time.time() < deadline:
        if os.path.exists(abs_path):
            sz = os.path.getsize(abs_path)
            if sz > 128 and sz == last_size:
                stable += 1
                if stable >= 2:
                    return abs_path
            else:
                stable = 0
                last_size = sz
        time.sleep(0.15)
    raise BridgeError(f"{bridge.name}: screenshot {abs_path} was not written within {timeout:.0f}s")


def wait_stage_up(
    bridge: BridgeClient,
    timeout: float = 180.0,
    press_title: bool = True,
    alive: Callable[[], bool] | None = None,
) -> dict[str, Any]:
    """Waits until stage_up is true (pressing A on title screen for solo). Records title/name-entry observations."""
    deadline = time.time() + timeout
    info: dict[str, Any] = {
        "stage_up": False,
        "title_name_missing_seen": False,
        "title_screen_seen": False,
        "stuck_on_title": False,
        "last_status": {},
        "last_ui": {},
    }
    last_press = 0.0
    title_since: float | None = None
    while time.time() < deadline:
        if alive is not None and not alive():
            raise BridgeError(f"{bridge.name}: process exited while waiting for stage_up")
        ok_st, st = bridge.safe_call("status")
        ok_ui, ui = bridge.safe_call("ui.screen")
        if ok_st:
            info["last_status"] = st
            if st.get("title_name_missing"):
                info["title_name_missing_seen"] = True
        if ok_ui:
            info["last_ui"] = ui
            if ui.get("title_name_missing"):
                info["title_name_missing_seen"] = True
            kind = ui.get("kind", "none")
            if kind == "title":
                info["title_screen_seen"] = True
                if title_since is None:
                    title_since = time.time()
                if press_title and (time.time() - last_press) >= 2.0:
                    bridge.safe_call("pad.press", button="A", frames=6)
                    last_press = time.time()
            else:
                title_since = None
        if ok_st and st.get("stage_up"):
            # Wait for black fade curtain and input lock to settle before returning
            fade_end = time.time() + 15.0
            while time.time() < fade_end:
                ok_u, u = bridge.safe_call("ui.screen")
                if ok_u:
                    info["last_ui"] = u
                    if not u.get("fade_out") and not u.get("fade_busy") and not u.get("loading"):
                        break
                time.sleep(0.25)
            time.sleep(2.0)
            info["stage_up"] = True
            return info
        # On world_client, if title_name_missing stays true on title for > 12s, stop early and record the bug
        if not press_title and info["title_name_missing_seen"] and title_since is not None and (time.time() - title_since) > 12.0:
            info["stuck_on_title"] = True
            return info
        time.sleep(0.5)
    if info["title_screen_seen"]:
        info["stuck_on_title"] = True
    return info
