#!/usr/bin/env python3
"""
Sandbox and slim a private Wine prefix and runtime on macOS.

Actions (opt-in via flags):
  --remove-z-drive          Remove dosdevices/z: so Windows apps cannot browse macOS '/'
  --disable-services ...    Set Start=4 on named services in system.reg (e.g. Eventlog winebus)
  --strip-gecko-mono        Remove share/wine/{gecko,mono} from a private runtime when
                            WINEDLLOVERRIDES disables mscoree/mshtml
"""

import argparse
import os
import re
import shutil


def remove_z_drive(prefix: str):
    z = os.path.join(prefix, "dosdevices", "z:")
    if os.path.islink(z) or os.path.exists(z):
        os.unlink(z)
        print(f"Removed {z}")
    else:
        print(f"Already absent: {z}")


def disable_services(prefix: str, services):
    reg_path = os.path.join(prefix, "system.reg")
    if not os.path.isfile(reg_path):
        raise FileNotFoundError(f"system.reg not found at {reg_path}")

    bak_path = reg_path + ".bak"
    if not os.path.exists(bak_path):
        shutil.copy2(reg_path, bak_path)
        print(f"Backed up system.reg -> {bak_path}")

    with open(reg_path, "r", encoding="utf-8", errors="surrogateescape") as f:
        text = f.read()

    for svc in services:
        pat = (
            r"(\[System\\\\ControlSet001\\\\Services\\\\"
            + re.escape(svc)
            + r"\][^\[]*?\"Start\"=dword:)[0-9a-fA-F]+"
        )
        text, count = re.subn(pat, r"\g<1>00000004", text, count=1, flags=re.IGNORECASE)
        print(f"Service {svc}: {'disabled (Start=4)' if count else 'not found'}")

    with open(reg_path, "w", encoding="utf-8", errors="surrogateescape") as f:
        f.write(text)


def dedup_prefix_dlls(prefix: str, runtime: str):
    import hashlib
    import subprocess

    rt_wine = os.path.join(runtime, "lib", "wine")
    win_dir = os.path.join(prefix, "drive_c", "windows")
    dedup_bytes = 0
    dedup_count = 0
    for sub_r, sub_w in (("x86_64-windows", "system32"), ("i386-windows", "syswow64")):
        rdir = os.path.join(rt_wine, sub_r)
        wdir = os.path.join(win_dir, sub_w)
        if not (os.path.isdir(rdir) and os.path.isdir(wdir)):
            continue
        for fn in os.listdir(wdir):
            p1 = os.path.join(rdir, fn)
            p2 = os.path.join(wdir, fn)
            if not (os.path.isfile(p1) and os.path.isfile(p2)):
                continue
            if os.path.islink(p1) or os.path.islink(p2):
                continue
            sz = os.path.getsize(p1)
            if sz == 0 or sz != os.path.getsize(p2):
                continue
            with open(p1, "rb") as f1, open(p2, "rb") as f2:
                if hashlib.sha256(f1.read()).digest() == hashlib.sha256(f2.read()).digest():
                    tmp = p2 + ".apfs_clone_tmp"
                    subprocess.check_call(["cp", "-c", p1, tmp])
                    os.replace(tmp, p2)
                    dedup_bytes += sz
                    dedup_count += 1
    print(f"APFS clone-deduped {dedup_count} identical DLLs ({dedup_bytes / 1e6:.1f} MB saved)")


def strip_gecko_mono(runtime: str):
    for sub in ("gecko", "mono"):
        target = os.path.join(runtime, "share", "wine", sub)
        if os.path.isdir(target):
            shutil.rmtree(target)
            print(f"Removed {target}")
        else:
            print(f"Already absent: {target}")


def main():
    ap = argparse.ArgumentParser(description="Sandbox and trim a private Wine prefix/runtime.")
    ap.add_argument("--prefix", help="Path to WINEPREFIX")
    ap.add_argument("--runtime", help="Path to private Wine root (containing bin/ and share/)")
    ap.add_argument("--remove-z-drive", action="store_true")
    ap.add_argument("--disable-services", nargs="+", metavar="SERVICE",
                    help="Services to disable in system.reg (e.g. Eventlog winebus)")
    ap.add_argument("--strip-gecko-mono", action="store_true",
                    help="Delete share/wine/gecko and share/wine/mono from --runtime")
    ap.add_argument("--dedup-dlls", action="store_true",
                    help="APFS clone-deduplicate identical DLLs between --prefix and --runtime")
    args = ap.parse_args()

    if args.remove_z_drive:
        if not args.prefix:
            ap.error("--remove-z-drive requires --prefix")
        remove_z_drive(os.path.expanduser(args.prefix))

    if args.disable_services:
        if not args.prefix:
            ap.error("--disable-services requires --prefix")
        disable_services(os.path.expanduser(args.prefix), args.disable_services)

    if args.strip_gecko_mono:
        if not args.runtime:
            ap.error("--strip-gecko-mono requires --runtime")
        strip_gecko_mono(os.path.expanduser(args.runtime))

    if args.dedup_dlls:
        if not (args.prefix and args.runtime):
            ap.error("--dedup-dlls requires both --prefix and --runtime")
        dedup_prefix_dlls(os.path.expanduser(args.prefix), os.path.expanduser(args.runtime))


if __name__ == "__main__":
    main()
