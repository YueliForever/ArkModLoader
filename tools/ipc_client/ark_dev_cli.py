#!/usr/bin/env python3
"""
ArkModLoader IPC Protocol v1 (JSON-RPC 2.0) Developer CLI & Lua REPL (M8.10).

Zero external dependencies — connects strictly to loopback 127.0.0.1 over TCP
(pair with `adb forward tcp:24680 tcp:24680` for Android devices).

Examples:
  python tools/ipc_client/ark_dev_cli.py handshake
  python tools/ipc_client/ark_dev_cli.py metrics
  python tools/ipc_client/ark_dev_cli.py eval "1 + 2 * 3" --mod ark.repl
  python tools/ipc_client/ark_dev_cli.py repl --mod demo.my_mod
  python tools/ipc_client/ark_dev_cli.py bp-set mod.demo 12 24
  python tools/ipc_client/ark_dev_cli.py stack
  python tools/ipc_client/ark_dev_cli.py vars
  python tools/ipc_client/ark_dev_cli.py --self-test
"""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import socket
import sys
import tempfile
import threading
from typing import Any, Dict, List, Optional

PROTOCOL_VERSION = "1.0"


def resolve_pairing_token(
    token: Optional[str] = None,
    token_file: Optional[str] = None,
) -> Optional[str]:
    """Resolve IPC pairing token from CLI arg, token file, or env vars (M9.10)."""
    if token:
        return token.strip()
    tf = token_file or os.environ.get("ARK_IPC_TOKEN_FILE")
    if tf:
        p = pathlib.Path(tf)
        if p.is_file():
            return p.read_text(encoding="utf-8").strip()
    env_tok = os.environ.get("ARK_IPC_TOKEN")
    if env_tok:
        return env_tok.strip()
    return None


class ArkJsonRpcClient:
    """Persistent line-delimited JSON-RPC 2.0 loopback TCP client."""

    def __init__(
        self,
        host: str = "127.0.0.1",
        port: int = 24680,
        timeout: float = 5.0,
        token: Optional[str] = None,
        mod_scope: Optional[List[str]] = None,
    ) -> None:
        if host not in ("127.0.0.1", "localhost"):
            raise ValueError(f"Refusing non-loopback IPC host '{host}' (security invariant)")
        self.host = host
        self.port = port
        self.timeout = timeout
        self.token = token
        self.mod_scope = list(mod_scope) if mod_scope else None
        self._next_id = 1
        self._sock: Optional[socket.socket] = None
        self._rx_buf = bytearray()
        self.notifications: List[Dict[str, Any]] = []

    def connect(self) -> None:
        if self._sock is None:
            self._sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
            self._sock.settimeout(self.timeout)

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            finally:
                self._sock = None

    def __enter__(self) -> "ArkJsonRpcClient":
        self.connect()
        return self

    def __exit__(self, *_exc: object) -> None:
        self.close()

    def _read_json_line(self) -> Dict[str, Any]:
        assert self._sock is not None
        while True:
            nl = self._rx_buf.find(b"\n")
            if nl != -1:
                line = bytes(self._rx_buf[:nl]).decode("utf-8", errors="replace").strip()
                del self._rx_buf[: nl + 1]
                if line:
                    return json.loads(line)
            chunk = self._sock.recv(4096)
            if not chunk:
                raise RuntimeError("IPC connection closed by ArkModLoader")
            self._rx_buf.extend(chunk)

    def call(self, method: str, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        self.connect()
        assert self._sock is not None
        req_id = self._next_id
        self._next_id += 1
        req = {
            "jsonrpc": "2.0",
            "id": req_id,
            "method": method,
            "params": params if params is not None else {},
        }
        wire = (json.dumps(req, separators=(",", ":"), ensure_ascii=False) + "\n").encode("utf-8")
        self._sock.sendall(wire)

        while True:
            msg = self._read_json_line()
            if "id" not in msg:
                self.notifications.append(msg)
                continue
            if msg.get("id") == req_id:
                return msg

    def handshake(
        self,
        client_name: str = "ark-dev-cli",
        token: Optional[str] = None,
        mod_scope: Optional[List[str]] = None,
    ) -> Dict[str, Any]:
        params: Dict[str, Any] = {
            "client_name": client_name,
            "protocol_version": PROTOCOL_VERSION,
        }
        tok = token if token is not None else self.token
        if tok:
            params["token"] = tok
        scopes = mod_scope if mod_scope is not None else self.mod_scope
        if scopes:
            params["mod_scope"] = list(scopes)
        return self.call("ark.handshake", params)


def run_repl(client: ArkJsonRpcClient, mod_id: str) -> int:
    hs = client.handshake("ark-dev-repl")
    if "error" in hs:
        print(f"[ERROR] Handshake failed: {hs['error']}", file=sys.stderr)
        return 1
    res = hs["result"]
    print(
        f"ArkModLoader Lua REPL (protocol={res.get('protocol')}, "
        f"loader={res.get('loader_version')}, mod={mod_id})"
    )
    print("Type Lua expressions/statements, or :metrics / :stack / :vars / :quit")
    while True:
        try:
            line = input(f"ark[{mod_id}]> ").strip()
        except (EOFError, KeyboardInterrupt):
            print()
            return 0
        if not line:
            continue
        if line in (":q", ":quit", ":exit"):
            return 0
        if line == ":metrics":
            print(json.dumps(client.call("ark.metrics"), indent=2, ensure_ascii=False))
            continue
        if line == ":stack":
            print(json.dumps(client.call("dap.stackTrace"), indent=2, ensure_ascii=False))
            continue
        if line == ":vars":
            print(json.dumps(client.call("dap.variables"), indent=2, ensure_ascii=False))
            continue
        reply = client.call("ark.eval", {"code": line, "mod_id": mod_id, "expression": True})
        if "error" in reply:
            print(f"! {reply['error'].get('message')}")
        else:
            r = reply.get("result", {})
            print(f"=> ({r.get('type', '?')}) {r.get('result', '')}")


def run_self_test() -> int:
    """In-process loopback TCP self-test verifying pairing auth, JSON-RPC 2.0 framing & notifications."""
    expected_token = "a1b2c3d4e5f60718293a4b5c6d7e8f90" * 2
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.bind(("127.0.0.1", 0))
    srv.listen(2)
    port = srv.getsockname()[1]

    def server_worker() -> None:
        for _ in range(2):
            conn, _ = srv.accept()
            authed = False
            with conn:
                f = conn.makefile("rwb")
                for raw in f:
                    req = json.loads(raw.decode("utf-8"))
                    method = req.get("method")
                    params = req.get("params") or {}
                    rid = req.get("id")
                    if method == "ark.handshake":
                        if params.get("token") != expected_token:
                            resp = {
                                "jsonrpc": "2.0",
                                "id": rid,
                                "error": {"code": -32004, "message": "Unauthorized: invalid pairing token"},
                            }
                        else:
                            authed = True
                            note = {
                                "jsonrpc": "2.0",
                                "method": "dap.stopped",
                                "params": {"reason": "breakpoint", "line": 4},
                            }
                            f.write((json.dumps(note) + "\n").encode("utf-8"))
                            resp = {
                                "jsonrpc": "2.0",
                                "id": rid,
                                "result": {
                                    "protocol": "ark-ipc/1.0",
                                    "protocol_version": "1.0",
                                    "authenticated": True,
                                    "developer_mode": True,
                                },
                            }
                    elif not authed:
                        resp = {
                            "jsonrpc": "2.0",
                            "id": rid,
                            "error": {"code": -32004, "message": "Unauthorized"},
                        }
                    elif method == "ark.eval":
                        resp = {
                            "jsonrpc": "2.0",
                            "id": rid,
                            "result": {"ok": True, "result": "42", "type": "number"},
                        }
                    else:
                        resp = {
                            "jsonrpc": "2.0",
                            "id": rid,
                            "error": {"code": -32601, "message": "not found"},
                        }
                    f.write((json.dumps(resp) + "\n").encode("utf-8"))
                    f.flush()
        srv.close()

    t = threading.Thread(target=server_worker, daemon=True)
    t.start()

    # 1. Missing/invalid pairing token must fail closed (-32004)
    with ArkJsonRpcClient("127.0.0.1", port, timeout=3.0, token="wrong-token") as bad_client:
        bad_hs = bad_client.handshake("self-test-bad")
        assert bad_hs["error"]["code"] == -32004, bad_hs

    # 2. Token loaded from --token-file authenticates cleanly
    with tempfile.NamedTemporaryFile("w", encoding="utf-8", delete=False) as tf:
        tf.write(expected_token + "\n")
        tok_path = tf.name
    try:
        resolved = resolve_pairing_token(token_file=tok_path)
        assert resolved == expected_token
    finally:
        os.unlink(tok_path)

    with ArkJsonRpcClient("127.0.0.1", port, timeout=3.0, token=expected_token) as client:
        hs = client.handshake("self-test")
        assert hs["result"]["protocol_version"] == "1.0" and hs["result"]["authenticated"] is True, hs
        assert len(client.notifications) == 1 and client.notifications[0]["method"] == "dap.stopped"
        ev = client.call("ark.eval", {"code": "6 * 7", "mod_id": "ark.repl"})
        assert ev["result"]["result"] == "42", ev
        bad = client.call("unknown.method")
        assert bad["error"]["code"] == -32601, bad

    t.join(timeout=2.0)
    print(
        "[PASS] ark_dev_cli.py self-test: pairing token auth (-32004 reject & token-file pass), "
        "JSON-RPC 2.0 handshake, notification queue, eval & error path verified"
    )
    return 0


def main(argv: List[str]) -> int:
    ap = argparse.ArgumentParser(description="ArkModLoader JSON-RPC 2.0 IPC v1 CLI & Lua REPL")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=24680)
    ap.add_argument("--token", default=None, help="IPC session pairing token (or ARK_IPC_TOKEN)")
    ap.add_argument("--token-file", default=None, help="Path to ipc_pairing_token.txt (or ARK_IPC_TOKEN_FILE)")
    ap.add_argument(
        "--mod-scope",
        action="append",
        default=None,
        help="Optional paired mod scope(s) to request during ark.handshake (repeatable)",
    )
    ap.add_argument("--self-test", action="store_true", help="Run offline loopback protocol self-test")
    sub = ap.add_subparsers(dest="cmd")

    sub.add_parser("handshake")
    sub.add_parser("ping")
    sub.add_parser("metrics")
    sub.add_parser("stack")
    sub.add_parser("vars")

    p_eval = sub.add_parser("eval")
    p_eval.add_argument("code")
    p_eval.add_argument("--mod", default="ark.repl")

    p_repl = sub.add_parser("repl")
    p_repl.add_argument("--mod", default="ark.repl")

    p_bp = sub.add_parser("bp-set")
    p_bp.add_argument("source")
    p_bp.add_argument("lines", nargs="+", type=int)

    p_bpc = sub.add_parser("bp-clear")
    p_bpc.add_argument("source", nargs="?", default="")

    p_rpc = sub.add_parser("rpc")
    p_rpc.add_argument("method")
    p_rpc.add_argument("--params", default="{}")

    args = ap.parse_args(argv)
    if args.self_test:
        return run_self_test()
    if not args.cmd:
        ap.print_help()
        return 2

    tok = resolve_pairing_token(args.token, args.token_file)
    with ArkJsonRpcClient(args.host, args.port, token=tok, mod_scope=args.mod_scope) as client:
        if args.cmd == "repl":
            return run_repl(client, args.mod)
        if args.cmd == "handshake":
            resp = client.handshake()
        else:
            hs = client.handshake()
            if "error" in hs:
                print(json.dumps(hs, indent=2, ensure_ascii=False))
                return 1
            if args.cmd == "ping":
                resp = client.call("ark.ping")
            elif args.cmd == "metrics":
                resp = client.call("ark.metrics")
            elif args.cmd == "stack":
                resp = client.call("dap.stackTrace")
            elif args.cmd == "vars":
                resp = client.call("dap.variables")
            elif args.cmd == "eval":
                resp = client.call("ark.eval", {"code": args.code, "mod_id": args.mod, "expression": True})
            elif args.cmd == "bp-set":
                resp = client.call("dap.setBreakpoints", {"source": args.source, "lines": args.lines})
            elif args.cmd == "bp-clear":
                resp = client.call("dap.clearBreakpoints", {"source": args.source})
            elif args.cmd == "rpc":
                resp = client.call(args.method, json.loads(args.params))
            else:
                raise ValueError(f"Unknown command: {args.cmd}")

    print(json.dumps(resp, indent=2, ensure_ascii=False))
    return 0 if "error" not in resp else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
