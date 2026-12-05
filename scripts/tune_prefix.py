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


if __name__ == "__main__":
    main()
