"""Check Lua 5.4 SDK examples and exact negative diagnostics with LuaLS 3.13.5."""

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from urllib.parse import unquote, urlparse

ROOT = Path(__file__).resolve().parents[1]
SAMPLES = ROOT / "tests/fixtures/luals"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--server", default="lua-language-server")
    ap.add_argument("--output", type=Path, help="Save the raw LuaLS diagnostics")
    args = ap.parse_args()
    version = subprocess.check_output([args.server, "--version"], text=True).strip()
    print(f"LuaLS {version} with {SAMPLES / '.luarc.json'}")
    expected = Counter()
    for line, code in enumerate((SAMPLES / "invalid.lua").read_text(encoding="utf8").splitlines(), 1):
        if match := re.search(r"-- expect ([\w-]+)$", code):
            expected["invalid.lua", line, match[1]] += 1
    if not expected:
        raise ValueError("missing expected LuaLS errors")
    with tempfile.TemporaryDirectory(prefix="ark-luals-") as tmp:
        work = Path(tmp) / "workspace"
        shutil.copytree(SAMPLES, work)
        shutil.copyfile(ROOT / "sdk/lua_meta/ark.meta.lua", work / "ark.meta.lua")
        log = Path(tmp) / "log"
        log.mkdir()
        subprocess.run([args.server, f"--check={work}", "--checklevel=Warning",
                        f"--logpath={log}", "--check_format=json"], check=True, timeout=90)
        raw = (log / "check.json").read_bytes()
        if args.output:
            args.output.write_bytes(raw)
        actual = Counter()
        for uri, entries in json.loads(raw).items():
            file = Path(unquote(urlparse(uri).path)).name
            for entry in entries:
                start = entry["range"]["start"]
                key = file, start["line"] + 1, entry["code"]
                print(*key, start["character"] + 1, entry["message"])
                actual[key] += 1
    if actual != expected:
        raise SystemExit(f"Missing {expected - actual}, unexpected {actual - expected}")
    print(f"PASS: clean SDK and valid.lua, {sum(actual.values())} expected negative diagnostics")


if __name__ == "__main__":
    main()

