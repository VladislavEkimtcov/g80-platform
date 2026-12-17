"""Command-line interface for g80card (spec 90 section 3, spec 91)."""

import argparse
import os
import re
import sys
import time
from pathlib import Path
from typing import Dict, List, Optional

from .card import CardError, card_state, format_state, install_card
from .core import CorePackError, pack_core
from .ed25519 import ed25519_public
from .index import parse as parse_index, verify_and_parse as verify_and_parse_index
from .minisign import MinisignError, key_id_for_public, pubkey_text, sign as sign_minisig
from .pkg import PackageError, check_package, pack_app

_SEED_HEX_RE = re.compile(r"^[0-9a-fA-F]{64}$")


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
    pa.add_argument("--requires-core", default=None, help="Lowest core version (X.Y.Z) the app needs")
    pa.add_argument("--description", default=None, help="One sentence for the owner")
    pa.add_argument("--maintainer", default=None)
    pa.add_argument("--homepage", default=None)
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

    ic = sub.add_parser("index-check", help="Validate a source index.json (and optional .minisig)")
    ic.add_argument("index_json", help="Path to index.json")
    ic.add_argument("--sig", default=None, help="Path to index.json.minisig")
    ic.add_argument("--pub", default=None, help="Path to minisign .pub file")
    subs["index-check"] = ic

    isg = sub.add_parser("index-sign", help="Sign index.json using an Ed25519 seed env var")
    isg.add_argument("index_json", help="Path to index.json")
    isg.add_argument(
        "--seed-env",
        default="G80_INDEX_SEED",
        help="Environment variable holding the 64-hex Ed25519 seed (default: G80_INDEX_SEED)",
    )
    subs["index-sign"] = isg

    kt = sub.add_parser("keygen-test", help="Generate a TEST Ed25519 seed + .pub pair")
    kt.add_argument("out_dir", help="Output directory for test.seed.hex and test.pub")
    subs["keygen-test"] = kt

    return top, subs


def _read_seed_from_env(env_name: str) -> bytes:
    raw = os.environ.get(env_name)
    if raw is None or not raw.strip():
        raise ValueError(f"environment variable {env_name} is not set or empty")
    seed_hex = raw.strip()
    if _SEED_HEX_RE.match(seed_hex) is None:
        raise ValueError(f"environment variable {env_name} must contain 64 hex characters")
    return bytes.fromhex(seed_hex)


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
                requires_core=args.requires_core,
                description=args.description,
                maintainer=args.maintainer,
                homepage=args.homepage,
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
        if args.cmd == "index-check":
            if (args.sig is None) != (args.pub is None):
                raise ValueError("--sig and --pub must be given together")
            idx_path = Path(args.index_json)
            index_bytes = idx_path.read_bytes()
            if args.sig is not None and args.pub is not None:
                sig_text = Path(args.sig).read_text(encoding="utf-8")
                pub_text = Path(args.pub).read_text(encoding="utf-8")
                parsed = verify_and_parse_index(index_bytes, sig_text, pub_text)
                print(
                    f"OK {args.index_json}: verified, {parsed['name']} "
                    f"({len(parsed['packages'])} packages)"
                )
            else:
                parsed = parse_index(index_bytes)
                print(f"OK {args.index_json}: {parsed['name']} ({len(parsed['packages'])} packages)")
            return 0
        if args.cmd == "index-sign":
            seed = _read_seed_from_env(args.seed_env)
            idx_path = Path(args.index_json)
            index_bytes = idx_path.read_bytes()
            parse_index(index_bytes)
            trusted = f"timestamp:{int(time.time())} file:{idx_path.name}"
            sig_text = sign_minisig(seed, index_bytes, trusted_comment=trusted)
            out_sig = idx_path.with_name(idx_path.name + ".minisig")
            out_sig.write_text(sig_text, encoding="utf-8", newline="\n")
            print(f"signed {out_sig}")
            return 0
        if args.cmd == "keygen-test":
            out_dir = Path(args.out_dir)
            out_dir.mkdir(parents=True, exist_ok=True)
            seed = os.urandom(32)
            pub = ed25519_public(seed)
            kid = key_id_for_public(pub)
            seed_path = out_dir / "test.seed.hex"
            pub_path = out_dir / "test.pub"
            seed_path.write_text(
                f"# TEST KEY - never sign a real index\n{seed.hex()}\n",
                encoding="utf-8",
                newline="\n",
            )
            os.chmod(seed_path, 0o600)
            pub_path.write_text(
                pubkey_text(
                    seed,
                    key_id=kid,
                    untrusted_comment=f"TEST KEY - never sign a real index ({kid.hex()})",
                ),
                encoding="utf-8",
                newline="\n",
            )
            print(f"wrote {seed_path} and {pub_path} (TEST KEY - never sign a real index)")
            return 0
    except (PackageError, CorePackError, CardError, MinisignError, ValueError, OSError) as exc:
        sys.stderr.write(f"g80card: {exc}\n")
        return 1
    return 2
