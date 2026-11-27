#!/usr/bin/env python3
"""
ArkModLoader PC Chart Editor Live Sync Client (M2.4 / Example 7).

Usage:
  1. Forward the device loopback port over USB:
       adb forward tcp:24680 tcp:24680
  2. Query snapshot / scrub clock / place notes / push AFF live:
       python tools/ipc_client/editor_sync_client.py snapshot
       python tools/ipc_client/editor_sync_client.py seek 12500
       python tools/ipc_client/editor_sync_client.py side 1
       python tools/ipc_client/editor_sync_client.py meta --title "Test" --artist "Editor"
       python tools/ipc_client/editor_sync_client.py speed 5.5
       python tools/ipc_client/editor_sync_client.py add-tap 3200 2
       python tools/ipc_client/editor_sync_client.py push-aff path/to/chart.aff --time 3200
"""

from __future__ import annotations

import argparse
import json
import socket
import sys
from pathlib import Path
from typing import Any, Dict


class EditorSyncClient:
    def __init__(self, host: str = "127.0.0.1", port: int = 24680, timeout: float = 5.0) -> None:
        self.host = host
        self.port = port
        self.timeout = timeout

    def send_command(self, payload: Dict[str, Any]) -> Dict[str, Any]:
        line = json.dumps(payload, separators=(",", ":"), ensure_ascii=False) + "\n"
        with socket.create_connection((self.host, self.port), timeout=self.timeout) as sock:
            sock.sendall(line.encode("utf-8"))
            buf = bytearray()
            while True:
                chunk = sock.recv(4096)
                if not chunk:
                    break
                buf.extend(chunk)
                if b"\n" in chunk:
                    break
        raw = bytes(buf).split(b"\n", 1)[0].decode("utf-8", errors="replace").strip()
        if not raw:
            raise RuntimeError("Empty response from ArkModLoader IPC bridge")
        return json.loads(raw)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="ArkModLoader PC Editor Sync CLI (127.0.0.1 loopback)")
    parser.add_argument("--host", default="127.0.0.1", help="Loopback host (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=24680, help="Forwarded TCP port (default: 24680)")
    sub = parser.add_subparsers(dest="action", required=True)

    sub.add_parser("ping")
    sub.add_parser("snapshot")

    p_seek = sub.add_parser("seek")
    p_seek.add_argument("time_ms", type=int)
    p_seek.add_argument("--keep-notes", action="store_true")
    p_seek.add_argument("--reset-score", action="store_true")

    p_freeze = sub.add_parser("freeze")
    p_freeze.add_argument("enabled", choices=["on", "off"])
    p_freeze.add_argument("--time", type=int, default=None)

    p_side = sub.add_parser("side")
    p_side.add_argument("side", type=int, choices=[0, 1, 2])
    p_side.add_argument("--bg", default="")

    p_meta = sub.add_parser("meta")
    p_meta.add_argument("--title", default="")
    p_meta.add_argument("--artist", default="")
    p_meta.add_argument("--difficulty", default="")

    p_speed = sub.add_parser("speed")
    p_speed.add_argument("speed", type=float)

    p_tap = sub.add_parser("add-tap")
    p_tap.add_argument("time_ms", type=int)
    p_tap.add_argument("lane", type=float)

    p_aff = sub.add_parser("push-aff")
    p_aff.add_argument("file", type=Path)
    p_aff.add_argument("--time", type=int, default=None)

    p_sb = sub.add_parser("sandbox")
    p_sb.add_argument("--title", default="Editor Sync Preview")

    args = parser.parse_args(argv)
    client = EditorSyncClient(args.host, args.port)

    cmd: Dict[str, Any]
    if args.action == "ping":
        cmd = {"cmd": "ping"}
    elif args.action == "snapshot":
        cmd = {"cmd": "snapshot"}
    elif args.action == "seek":
        cmd = {
            "cmd": "seek",
            "time_ms": args.time_ms,
            "reset_notes": not args.keep_notes,
            "reset_score": args.reset_score,
        }
    elif args.action == "freeze":
        cmd = {"cmd": "freeze", "enabled": args.enabled == "on"}
        if args.time is not None:
            cmd["time_ms"] = args.time
    elif args.action == "side":
        cmd = {"cmd": "set_side", "side": args.side, "bg": args.bg}
    elif args.action == "meta":
        cmd = {
            "cmd": "set_meta",
            "title": args.title,
            "artist": args.artist,
            "difficulty": args.difficulty,
        }
    elif args.action == "speed":
        cmd = {"cmd": "set_scroll_speed", "speed": args.speed}
    elif args.action == "add-tap":
        cmd = {"cmd": "add_tap", "time_ms": args.time_ms, "lane": args.lane}
    elif args.action == "push-aff":
        cmd = {"cmd": "apply_aff", "aff": args.file.read_text(encoding="utf-8")}
        if args.time is not None:
            cmd["preserve_time_ms"] = args.time
    elif args.action == "sandbox":
        cmd = {"cmd": "spawn_sandbox", "title": args.title}
    else:
        raise ValueError(f"Unsupported action: {args.action}")

    resp = client.send_command(cmd)
    print(json.dumps(resp, indent=2, ensure_ascii=False))
    return 0 if resp.get("ok") else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
