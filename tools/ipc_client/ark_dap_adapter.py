#!/usr/bin/env python3
"""
ArkModLoader VS Code Debug Adapter Protocol (DAP) Bridge (M8.10).

Speaks standard `Content-Length:` framed DAP over stdio for VS Code and forwards
debugging requests to ArkModLoader's loopback JSON-RPC 2.0 IPC v1 server
(`127.0.0.1:24680`, e.g. via `adb forward tcp:24680 tcp:24680`).

Zero third-party dependencies.
"""

from __future__ import annotations

import argparse
import io
import json
import socket
import sys
import tempfile
import threading
from pathlib import Path
from typing import Any, BinaryIO, Dict, List, Optional

from ark_dev_cli import ArkJsonRpcClient, resolve_pairing_token


def read_dap_message(stream: BinaryIO) -> Optional[Dict[str, Any]]:
    headers: Dict[str, str] = {}
    while True:
        line = stream.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        decoded = line.decode("ascii", errors="replace").strip()
        if ":" in decoded:
            k, v = decoded.split(":", 1)
            headers[k.strip().lower()] = v.strip()
    length = int(headers.get("content-length", "0"))
    if length <= 0:
        return None
    body = stream.read(length)
    if len(body) < length:
        return None
    return json.loads(body.decode("utf-8"))


def write_dap_message(stream: BinaryIO, payload: Dict[str, Any]) -> None:
    body = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    header = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
    stream.write(header)
    stream.write(body)
    stream.flush()


class ArkDapAdapter:
    def __init__(
        self,
        inp: BinaryIO,
        out: BinaryIO,
        default_port: int = 24680,
        default_token: Optional[str] = None,
        default_token_file: Optional[str] = None,
        default_mod_scope: Optional[List[str]] = None,
    ) -> None:
        self._in = inp
        self._out = out
        self._default_port = default_port
        self._default_token = default_token
        self._default_token_file = default_token_file
        self._default_mod_scope = list(default_mod_scope) if default_mod_scope else None
        self._seq = 1
        self._client: Optional[ArkJsonRpcClient] = None
        self._mod_root: Path | None = None
        self._mod_id = ""
        self._entry = ""
        self._lock = threading.RLock()
        self._closed = threading.Event()

    def _send(self, msg: Dict[str, Any]) -> None:
        msg["seq"] = self._seq
        self._seq += 1
        write_dap_message(self._out, msg)

    def _reply(self, req: Dict[str, Any], success: bool = True, body: Optional[Dict[str, Any]] = None,
               message: str = "") -> None:
        resp: Dict[str, Any] = {
            "type": "response",
            "request_seq": req.get("seq", 0),
            "success": success,
            "command": req.get("command", ""),
        }
        if body is not None:
            resp["body"] = body
        if not success and message:
            resp["message"] = message
        self._send(resp)

    def _event(self, name: str, body: Optional[Dict[str, Any]] = None) -> None:
        ev: Dict[str, Any] = {"type": "event", "event": name}
        if body is not None:
            ev["body"] = body
        self._send(ev)

    def _flush_rpc_notifications(self) -> None:
        if not self._client:
            return
        while self._client.notifications:
            note = self._client.notifications.pop(0)
            if note.get("method") == "dap.stopped":
                p = note.get("params", {})
                self._event(
                    "stopped",
                    {
                        "reason": p.get("reason", "breakpoint"),
                        "threadId": p.get("threadId", 1),
                        "allThreadsStopped": True,
                    },
                )

    def _forward(self, req: Dict[str, Any], rpc_method: str, params: Dict[str, Any]) -> None:
        if not self._client:
            self._reply(req, False, message="Not attached to ArkModLoader IPC server")
            return
        reply = self._client.call(rpc_method, params)
        self._flush_rpc_notifications()
        if "error" in reply:
            self._reply(req, False, message=str(reply["error"].get("message", "RPC error")))
        else:
            body = reply.get("result", {})
            if not isinstance(body, dict):
                body = {"result": body}
            for frame in body.get("stackFrames", []):
                frame["source"] = self._local_source(frame["source"].get("path", ""))
            if rpc_method == "dap.setBreakpoints":
                for breakpoint in body.get("breakpoints", []):
                    if isinstance(breakpoint.get("source"), str):
                        breakpoint["source"] = self._local_source(breakpoint["source"])
            self._reply(req, True, body=body)

    def _local_source(self, source: str) -> Dict[str, Any]:
        if self._mod_root:
            relative = self._entry if source == self._mod_id else source.removeprefix(self._mod_id + "/")
            if source == self._mod_id or relative != source:
                candidate = (self._mod_root / relative).resolve()
                if candidate.is_relative_to(self._mod_root):
                    return {"name": candidate.name, "path": str(candidate)}
        return {"name": source.rsplit("/", 1)[-1], **({"path": source} if not self._mod_root else {})}

    def _poll_notifications(self) -> None:
        while not self._closed.wait(0.25):
            with self._lock:
                if not self._client:
                    continue
                try:
                    self._client.poll_notifications()
                    self._flush_rpc_notifications()
                except (OSError, RuntimeError, ValueError):
                    self._client.close()
                    self._client = None
                    self._event("terminated")

    def handle_request(self, req: Dict[str, Any]) -> bool:
        cmd = req.get("command", "")
        args = req.get("arguments") or {}

        if cmd == "initialize":
            self._reply(
                req,
                True,
                body={
                    "supportsConfigurationDoneRequest": True,
                    "supportsEvaluateForHovers": True,
                    "supportsSetVariable": False,
                },
            )
            self._event("initialized")
            return True

        if cmd in ("attach", "launch"):
            self._mod_root = None
            self._mod_id = ""
            self._entry = ""
            host = str(args.get("host", "127.0.0.1"))
            port = int(args.get("port", self._default_port))
            token = resolve_pairing_token(
                args.get("token") or self._default_token,
                args.get("tokenFile") or args.get("token_file") or self._default_token_file,
            )
            raw_scope = args.get("modScope") or args.get("mod_scope") or self._default_mod_scope
            if isinstance(raw_scope, str):
                mod_scope: Optional[List[str]] = [raw_scope]
            elif isinstance(raw_scope, list):
                mod_scope = [str(x) for x in raw_scope if x]
            else:
                mod_scope = None
            if args.get("modRoot"):
                try:
                    root = Path(args["modRoot"]).resolve(strict=True)
                    manifest = json.loads((root / "mod.json").read_text(encoding="utf-8"))
                    self._mod_id = manifest["id"]
                    self._entry = manifest["entry_script"]
                    if not isinstance(self._mod_id, str) or not isinstance(self._entry, str):
                        raise ValueError("id and entry_script must be strings")
                    self._entry = (root / self._entry).resolve().relative_to(root).as_posix()
                    self._mod_root = root
                    mod_scope = mod_scope or [self._mod_id]
                    if self._mod_id not in mod_scope:
                        raise ValueError("modRoot Mod ID is outside modScope")
                except (OSError, KeyError, ValueError, TypeError) as exc:
                    self._reply(req, False, message=f"Invalid modRoot: {exc}")
                    return True
            if self._client:
                self._client.close()
            self._client = ArkJsonRpcClient(host, port, token=token, mod_scope=mod_scope)
            hs = self._client.handshake("vscode-ark-dap", token=token, mod_scope=mod_scope)
            self._flush_rpc_notifications()
            if "error" in hs:
                self._client.close()
                self._client = None
                self._reply(req, False, message=str(hs["error"].get("message", "handshake failed")))
            else:
                self._reply(req, True)
            return True

        if cmd == "configurationDone":
            self._reply(req, True)
            return True

        if cmd == "setBreakpoints":
            if self._mod_root:
                try:
                    path = Path(args["source"]["path"]).resolve()
                    relative = path.relative_to(self._mod_root).as_posix()
                    if path.suffix != ".lua":
                        raise ValueError("Expected a Lua source file")
                    key = self._mod_id if relative == self._entry else f"{self._mod_id}/{relative}"
                    args = {**args, "source": key}
                except (KeyError, ValueError, TypeError) as exc:
                    self._reply(req, False, message=f"Source is outside modRoot or invalid: {exc}")
                    return True
            self._forward(req, "dap.setBreakpoints", args)
            return True

        if cmd in ("ui.dump_tree", "ui.hit_test", "ui.highlight_node", "events.trace_snapshot"):
            args = {"mod_id": self._mod_id, **args}
            self._forward(req, cmd, args)
            return True

        if cmd == "threads":
            self._forward(req, "dap.threads", {})
            return True

        if cmd == "stackTrace":
            self._forward(req, "dap.stackTrace", args)
            return True

        if cmd == "scopes":
            self._forward(req, "dap.scopes", args)
            return True

        if cmd == "variables":
            self._forward(req, "dap.variables", args)
            return True

        if cmd == "evaluate":
            self._forward(req, "dap.evaluate", args)
            return True

        if cmd == "continue":
            self._forward(req, "dap.continue", args)
            return True

        if cmd in ("next", "stepIn"):
            self._forward(req, f"dap.{cmd}", args)
            return True

        if cmd == "disconnect":
            if self._client:
                try:
                    self._client.call("dap.disconnect", {})
                finally:
                    self._client.close()
                    self._client = None
            self._reply(req, True)
            return False

        self._reply(req, False, message=f"Unsupported DAP command: {cmd}")
        return True

    def run(self) -> int:
        worker = threading.Thread(target=self._poll_notifications, daemon=True)
        worker.start()
        try:
            while True:
                msg = read_dap_message(self._in)
                if msg is None:
                    break
                if msg.get("type") == "request":
                    with self._lock:
                        if not self.handle_request(msg):
                            break
        finally:
            self._closed.set()
            worker.join()
            if self._client:
                self._client.close()
        return 0


def run_self_test() -> int:
    expected_token = "0123456789abcdef" * 4
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.bind(("127.0.0.1", 0))
    srv.listen(2)
    port = srv.getsockname()[1]

    def mock_ark_ipc() -> None:
        for _ in range(2):
            conn, _ = srv.accept()
            with conn:
                f = conn.makefile("rwb")
                for raw in f:
                    req = json.loads(raw.decode("utf-8"))
                    m = req["method"]
                    params = req.get("params") or {}
                    rid = req["id"]
                    if m == "ark.handshake":
                        if params.get("token") != expected_token:
                            err = {"code": -32004, "message": "Unauthorized: invalid pairing token"}
                            f.write((json.dumps({"jsonrpc": "2.0", "id": rid, "error": err}) + "\n").encode("utf-8"))
                            f.flush()
                            continue
                        res = {
                            "protocol": "ark-ipc/1.0",
                            "protocol_version": "1.0",
                            "authenticated": True,
                            "developer_mode": True,
                        }
                    elif m == "dap.setBreakpoints":
                        res = {"breakpoints": [{"verified": True, "line": 10, "source": params["source"]}]}
                    elif m == "dap.stackTrace":
                        res = {"stackFrames": [{"source": {"path": "mod.demo/ui/view.lua"}, "line": 10}]}
                    elif m == "dap.threads":
                        res = {"threads": [{"id": 1, "name": "Lua Main/GL VM"}]}
                    elif m == "dap.evaluate":
                        res = {"result": "99", "type": "number", "variablesReference": 0}
                    elif m == "dap.disconnect":
                        res = {"disconnected": True}
                    else:
                        res = {}
                    f.write((json.dumps({"jsonrpc": "2.0", "id": rid, "result": res}) + "\n").encode("utf-8"))
                    f.flush()
        srv.close()

    t = threading.Thread(target=mock_ark_ipc, daemon=True)
    t.start()

    in_buf = io.BytesIO()
    out_buf = io.BytesIO()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        (root / "mod.json").write_text('{"id":"mod.demo","entry_script":"main.lua"}', encoding="utf-8")
        source = str(root / "ui" / "view.lua")
        requests = [
            ("initialize", {}),
            ("attach", {"host": "127.0.0.1", "port": port, "token": "wrong"}),
            ("attach", {"host": "127.0.0.1", "port": port, "token": expected_token, "modRoot": str(root)}),
            ("setBreakpoints", {"source": {"path": source}, "lines": [10]}),
            ("threads", {}),
            ("stackTrace", {}),
            ("evaluate", {"expression": "90 + 9"}),
            ("disconnect", {}),
        ]
        for seq, (cmd, args) in enumerate(requests, start=1):
            write_dap_message(in_buf, {"seq": seq, "type": "request", "command": cmd, "arguments": args})
        in_buf.seek(0)
        adapter = ArkDapAdapter(in_buf, out_buf, default_port=port)
        assert adapter.run() == 0
    t.join(timeout=2.0)

    out_buf.seek(0)
    msgs = []
    while True:
        m = read_dap_message(out_buf)
        if m is None:
            break
        msgs.append(m)

    cmds = [(m["type"], m.get("command") or m.get("event"), m.get("success")) for m in msgs]
    assert ("response", "initialize", True) in cmds, cmds
    assert ("event", "initialized", None) in cmds, cmds
    assert ("response", "attach", False) in cmds, cmds
    assert ("response", "attach", True) in cmds, cmds
    assert ("response", "setBreakpoints", True) in cmds, cmds
    assert next(msg for msg in msgs if msg.get("command") == "setBreakpoints")["body"]["breakpoints"][0]["source"]["path"] == source
    assert next(msg for msg in msgs if msg.get("command") == "stackTrace")["body"]["stackFrames"][0]["source"]["path"] == source
    assert ("response", "evaluate", True) in cmds, cmds
    assert ("response", "disconnect", True) in cmds, cmds
    print(
        "[PASS] ark_dap_adapter.py self-test: pairing token reject/accept & "
        "Content-Length DAP <-> JSON-RPC 2.0 round-trip verified"
    )
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description="ArkModLoader VS Code DAP stdio adapter (M8.10 / M9.10)")
    ap.add_argument("--port", type=int, default=24680)
    ap.add_argument("--token", default=None, help="IPC session pairing token (or ARK_IPC_TOKEN)")
    ap.add_argument("--token-file", default=None, help="Path to ipc_pairing_token.txt (or ARK_IPC_TOKEN_FILE)")
    ap.add_argument("--mod-scope", action="append", default=None, help="Optional paired mod scope(s)")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args(argv)
    if args.self_test:
        return run_self_test()
    adapter = ArkDapAdapter(
        sys.stdin.buffer,
        sys.stdout.buffer,
        default_port=args.port,
        default_token=args.token,
        default_token_file=args.token_file,
        default_mod_scope=args.mod_scope,
    )
    return adapter.run()


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
