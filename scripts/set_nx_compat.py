#!/usr/bin/env python3
"""
Audit and patch IMAGE_DLLCHARACTERISTICS_NX_COMPAT (0x0100) on Windows PE
binaries (EXEs/DLLs).

Why:
  Under Wine + Rosetta 2 on Apple Silicon, if a 32-bit process loads any
  EXE or DLL without NX_COMPAT set, Wine falls back to mapping memory RWX,
  which triggers Rosetta's slow self-modifying-code path and can drop frame
  rates to single digits.

Examples:
  # Audit a directory without modifying anything:
  python3 set_nx_compat.py --dry-run "/path/to/game"

  # Patch all DLLs/EXEs missing NX_COMPAT, saving backups first:
  python3 set_nx_compat.py --backup-dir "/path/to/backups/nx" "/path/to/game"
"""

import argparse
import os
import shutil
import struct
import sys

IMAGE_DLLCHARACTERISTICS_NX_COMPAT = 0x0100
IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE = 0x0040
IMAGE_FILE_LARGE_ADDRESS_AWARE = 0x0020


def inspect_pe(path: str):
    with open(path, "rb") as f:
        buf = f.read(4096)
    if len(buf) < 0x40 or buf[:2] != b"MZ":
        return None
    pe_off = struct.unpack_from("<I", buf, 0x3C)[0]
    if pe_off + 96 > len(buf) or buf[pe_off : pe_off + 4] != b"PE\x00\x00":
        return None
    machine, _, _, _, _, opt_sz, chars = struct.unpack_from("<HHIIIHH", buf, pe_off + 4)
    magic = struct.unpack_from("<H", buf, pe_off + 24)[0]
    if magic not in (0x10B, 0x20B) or opt_sz < 72:
        return None
    dll_chars_off = pe_off + 24 + 70
    dll_chars = struct.unpack_from("<H", buf, dll_chars_off)[0]
    return {
        "machine": machine,
        "magic": magic,
        "chars": chars,
        "dll_chars": dll_chars,
        "dll_chars_off": dll_chars_off,
        "nx": bool(dll_chars & IMAGE_DLLCHARACTERISTICS_NX_COMPAT),
        "aslr": bool(dll_chars & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE),
        "laa": bool(chars & IMAGE_FILE_LARGE_ADDRESS_AWARE),
    }


def collect_targets(paths, recursive: bool):
    exts = {".dll", ".exe", ".ocx", ".ax"}
    out = []
    for p in paths:
        if os.path.isfile(p):
            out.append(p)
        elif os.path.isdir(p):
            if recursive:
                for root, _, files in os.walk(p):
                    for fn in sorted(files):
                        if os.path.splitext(fn)[1].lower() in exts:
                            out.append(os.path.join(root, fn))
            else:
                for fn in sorted(os.listdir(p)):
                    full = os.path.join(p, fn)
                    if os.path.isfile(full) and os.path.splitext(fn)[1].lower() in exts:
                        out.append(full)
    return out


def main():
    ap = argparse.ArgumentParser(description="Audit and set NX_COMPAT on PE binaries for Wine + Rosetta 2.")
    ap.add_argument("paths", nargs="+", help="PE files or directories to scan")
    ap.add_argument("-r", "--recursive", action="store_true", help="Recurse into subdirectories")
    ap.add_argument("--dry-run", action="store_true", help="Report PE flags without modifying files")
    ap.add_argument("--backup-dir", help="Copy original files here before patching")
    args = ap.parse_args()

    targets = collect_targets(args.paths, args.recursive)
    if not targets:
        print("No PE targets found.", file=sys.stderr)
        return 1

    if args.backup_dir and not args.dry_run:
        os.makedirs(args.backup_dir, exist_ok=True)

    patched = 0
    missing = 0
    for path in targets:
        info = inspect_pe(path)
        if not info:
            continue
        arch = "x86" if info["magic"] == 0x10B else "x64"
        status = "OK" if info["nx"] else "MISSING NX"
        print(
            f"{os.path.basename(path):32s} {arch}  "
            f"NX={str(info['nx']):5s}  LAA={str(info['laa']):5s}  "
            f"ASLR={str(info['aslr']):5s}  [{status}]"
        )
        if not info["nx"]:
            missing += 1
            if not args.dry_run:
                if args.backup_dir:
                    bak = os.path.join(args.backup_dir, os.path.basename(path))
                    if not os.path.exists(bak):
                        shutil.copy2(path, bak)
                with open(path, "r+b") as f:
                    f.seek(info["dll_chars_off"])
                    f.write(struct.pack("<H", info["dll_chars"] | IMAGE_DLLCHARACTERISTICS_NX_COMPAT))
                patched += 1

    if args.dry_run:
        print(f"\nDry run complete: {missing} binary(ies) missing NX_COMPAT.")
    else:
        print(f"\nPatched {patched} binary(ies) with NX_COMPAT.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
