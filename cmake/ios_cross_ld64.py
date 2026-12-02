#!/usr/bin/env python3
"""
Cross-platform Darwin Mach-O linker driver wrapping `ld.lld -flavor darwin` for
CMake iOS arm64 cross-compilation from Windows and Linux.

Translates standard Clang driver link flags (e.g. `-Wl,-dead_strip`,
`-Wl,-exported_symbol,_foo`, `-isysroot <sdk>`, `-install_name <name>`)
into direct `ld.lld -flavor darwin` arguments so `CMakeLists.txt` can share
identical `target_link_options` across native macOS AppleClang and cross LLVM.
"""
from __future__ import annotations

import os
import subprocess
import sys


def main() -> int:
    args = sys.argv[1:]
    lld_path = ""
    sdk_root = ""
    min_ios = "14.0"
    sdk_ver = "16.5"
    out_args: list[str] = []

    i = 0
    while i < len(args):
        a = args[i]
        if a == "--lld" and i + 1 < len(args):
            lld_path = args[i + 1]
            i += 2
            continue
        if a == "--syslibroot" and i + 1 < len(args):
            sdk_root = args[i + 1]
            i += 2
            continue
        if a == "--min-ios" and i + 1 < len(args):
            min_ios = args[i + 1]
            i += 2
            continue
        if a == "--sdk-version" and i + 1 < len(args):
            sdk_ver = args[i + 1]
            i += 2
            continue
        if a.startswith("-install_name"):
            rest = a[len("-install_name"):]
            if not rest and i + 1 < len(args):
                rest = args[i + 1]
                i += 2
            else:
                i += 1
            out_args.extend(["-install_name", rest.replace("\\", "/")])
            continue
        if a == "-framework" and i + 1 < len(args):
            out_args.extend(["-framework", args[i + 1]])
            i += 2
            continue
        if a.startswith("-framework "):
            out_args.extend(["-framework", a.split(" ", 1)[1].strip()])
            i += 1
            continue
        # Strip Clang-driver-only flags that ld64.lld does not take directly
        if a in ("-shared", "-dynamiclib", "-fobjc-arc", "-fPIC", "-fpic", "-stdlib=libc++", "-nodefaultlibs", "-g", "-DNDEBUG"):
            i += 1
            continue
        if (
            a.startswith("-target=")
            or a.startswith("--target=")
            or a.startswith("--sysroot=")
            or a.startswith("-miphoneos-version-min=")
            or a.startswith("-O")
            or a.startswith("-D")
            or a.startswith("-f")
            or (a.startswith("-W") and not a.startswith("-Wl,"))
        ):
            i += 1
            continue
        if a in ("-target", "--target", "-isysroot", "-arch") and i + 1 < len(args):
            if a == "-isysroot" and not sdk_root:
                sdk_root = args[i + 1]
            i += 2
            continue
        if a.startswith("-Wl,"):
            parts = a[4:].split(",")
            out_args.extend(p for p in parts if p)
            i += 1
            continue
        # Handle CMake quoted "-framework Foundation" passed as single arg
        out_args.append(a)
        i += 1

    if not lld_path:
        print("ios_cross_ld64.py: missing --lld path", file=sys.stderr)
        return 2

    cmd = [
        lld_path,
        "-flavor", "darwin",
        "-dylib",
        "-arch", "arm64",
        "-platform_version", "ios", min_ios, sdk_ver,
    ]
    if sdk_root:
        cmd.extend(["-syslibroot", sdk_root])
    cmd.extend(out_args)
    cmd.extend(["-lc++", "-lSystem", "-lobjc"])

    proc = subprocess.run(cmd)
    return proc.returncode


if __name__ == "__main__":
    raise SystemExit(main())
