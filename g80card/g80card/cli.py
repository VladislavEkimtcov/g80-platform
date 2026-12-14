"""Command-line interface for g80card (spec 90 section 3)."""

import argparse
import sys
from typing import Dict, List, Optional

from .card import CardError, card_state, format_state, install_card
from .core import CorePackError, pack_core
from .pkg import PackageError, check_package, pack_app


def _build_parsers():
    top = argparse.ArgumentParser(prog="g80card", description="G80 package and cartridge tool")
    sub = top.add_subparsers(dest="cmd", required=True)
    subs: Dict[str, argparse.ArgumentParser] = {}

    pa = sub.add_parser("pack-app", help="Pack an app build folder into a .g80pkg")
    pa.add_argument("build_dir", help="App build directory containing app.json")
    pa.add_argument("out_pkg", help="Output .g80pkg path")
    pa.add_argument("--version", default=None, help="Override version (MAJOR.MINOR.PATCH)")
    pa.add_argument("--media", default=None, help="Comma-separated media list (sd,usb)")
    pa.add_argument("--cars", default=None, help="Comma-separated tested car builds")
    subs["pack-app"] = pa

    pc = sub.add_parser("pack-core", help="Pack g80.core from a built g80-platform tree")
    pc.add_argument("platform_root", help="Path to built g80-platform root")
    pc.add_argument("out_pkg", help="Output .g80pkg path")
    subs["pack-core"] = pc

    ck = sub.add_parser("check", help="Validate a .g80pkg against spec 90 section 1")
    ck.add_argument("pkg", help="Path to .g80pkg file")
    subs["check"] = ck

    ins = sub.add_parser("install", help="Install packages onto a card root and optionally arm")
    ins.add_argument("card_root", help="Card root directory")
    ins.add_argument("--core", dest="core_pkg", default=None, help="Core package (.g80pkg)")
    ins.add_argument(
        "--arm",
        choices=("install", "restore", "stock"),
        default=None,
        help="Arm card for install, restore, or stock",
    )
    ins.add_argument("--update-dir", default=None, help="Factory update directory fallback")
    ins.add_argument("apps", nargs="*", help="App .g80pkg files to place on the card")
    subs["install"] = ins

    st = sub.add_parser("state", help="Print card state summary")
    st.add_argument("card_root", help="Card root directory")
    subs["state"] = st

    return top, subs


def main(argv: Optional[List[str]] = None) -> int:
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    top, subs = _build_parsers()

    if not raw_argv or raw_argv[0] in ("-h", "--help"):
        top.parse_args(raw_argv)
        return 0

    cmd = raw_argv[0]
    if cmd not in subs:
        top.parse_args(raw_argv)
        return 2

    args = subs[cmd].parse_intermixed_args(raw_argv[1:])
    args.cmd = cmd

    try:
        if args.cmd == "pack-app":
            meta = pack_app(
                args.build_dir,
                args.out_pkg,
                version=args.version,
                media=args.media,
                cars=args.cars,
            )
            print(f"packed {meta['id']}-{meta['version']}.g80pkg ({len(meta['files'])} files, {meta['size_kb']} KB)")
            return 0
        if args.cmd == "pack-core":
            meta = pack_core(args.platform_root, args.out_pkg)
            print(
                f"packed {meta['id']}-{meta['version']}.g80pkg "
                f"(shell {meta['shell']}, launcher {meta['launcher']}, {len(meta['files'])} files)"
            )
            return 0
        if args.cmd == "check":
            meta = check_package(args.pkg)
            print(f"OK {args.pkg}: {meta['type']} {meta['id']} {meta['version']} ({len(meta['files'])} files)")
            return 0
        if args.cmd == "install":
            install_card(
                args.card_root,
                core_pkg=args.core_pkg,
                arm=args.arm,
                update_dir=args.update_dir,
                app_pkgs=args.apps,
            )
            return 0
        if args.cmd == "state":
            sys.stdout.write(format_state(card_state(args.card_root)))
            return 0
    except (PackageError, CorePackError, CardError) as exc:
        sys.stderr.write(f"g80card: {exc}\n")
        return 1
    return 2
