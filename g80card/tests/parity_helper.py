#!/usr/bin/env python3
"""Helper for g80card/tests/parity.sh: synthetic fixtures, half-disarm prep, and tree comparison."""

import argparse
import hashlib
import json
import os
import shutil
import stat
import struct
import sys
import zlib
from pathlib import Path
from typing import Dict, List, Set, Tuple


def _png_1x1(rgb: Tuple[int, int, int]) -> bytes:
    """Return a valid 1x1 RGB PNG image."""
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0)
    raw = b"\x00" + bytes(rgb)
    idat = zlib.compress(raw)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def _write_bytes(path: Path, data: bytes, mode: int = 0o644) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    os.chmod(path, mode)


def cmd_make_apps(args: argparse.Namespace) -> int:
    root = Path(args.platform_copy)
    specs = [
        ("alpha", "Alpha Test App", 1, (200, 40, 40)),
        ("beta", "Beta Test App", 2, (40, 120, 220)),
    ]
    for app_id, name, version, rgb in specs:
        src_dir = root / app_id
        build_dir = root / "build" / app_id
        app_json = json.dumps(
            {
                "id": app_id,
                "name": name,
                "version": version,
                "description": f"Synthetic {app_id} app for parity test",
            },
            indent=2,
        ).encode("utf-8") + b"\n"

        _write_bytes(src_dir / "build.sh", b"#!/usr/bin/env bash\nexit 0\n", 0o755)
        _write_bytes(src_dir / "app.json", app_json, 0o644)

        _write_bytes(build_dir / "app.json", app_json, 0o644)
        _write_bytes(build_dir / "bin" / app_id, f"#!/bin/sh\necho {app_id}\n".encode("utf-8"), 0o755)
        _write_bytes(build_dir / "data" / "icon.png", _png_1x1(rgb), 0o644)

        # Files that both make_cartridge.sh and pack-app must exclude:
        _write_bytes(build_dir / "obj" / "x.o", f"obj-{app_id}\n".encode("utf-8"), 0o644)
        _write_bytes(build_dir / "a.o", f"a-{app_id}\n".encode("utf-8"), 0o644)
        _write_bytes(build_dir / ".DS_Store", f"ds-{app_id}\n".encode("utf-8"), 0o644)
        _write_bytes(build_dir / "save" / "s.txt", f"save-{app_id}\n".encode("utf-8"), 0o644)
        _write_bytes(build_dir / "x.dSYM" / "y", f"dsym-{app_id}\n".encode("utf-8"), 0o644)
    return 0


def cmd_make_fixture(args: argparse.Namespace) -> int:
    card = Path(args.card_dir)
    if card.exists():
        shutil.rmtree(card)
    card.mkdir(parents=True, exist_ok=True)

    if args.empty:
        return 0

    xml_lines = [
        '<?xml version="1.0" encoding="utf-8"?>',
        "<dhavn>",
        "\t<upgrade-mode>user</upgrade-mode>",
        "\t<build-date>2026-01-01</build-date>",
        "\t<version>XX.TST.SOP.10.001</version>",
        "\t<versionCountry>XX.TST.SOP.10.001</versionCountry>",
        "</dhavn>",
    ]
    xml_bytes = ("\r\n".join(xml_lines) + "\r\n").encode("utf-8")
    _write_bytes(card / ".lge.upgrade.xml", xml_bytes, 0o644)

    if args.ours_no_state:
        ours = Path(args.ours_no_state)
        _write_bytes(card / "AppUpgrade", ours.read_bytes(), 0o755)
    else:
        _write_bytes(card / "AppUpgrade", b"#!/bin/sh\n# synthetic OEM AppUpgrade\necho oem\n", 0o644)

    ver_lines = [
        "+|100|XX.TST.SOP.10.001|GN|2017_G80_9_2_in_touch_USA|4|0",
        "2017_G80_9_2_in_touch_USA|.lge.upgrade.xml|1|111111|222|1",
        "2017_G80_9_2_in_touch_USA|AppUpgrade|2|333333|444|1",
        "2017_G80_9_2_in_touch_USA\\Data|map.bin|3|555555|16|0",
    ]
    ver_bytes = ("\n".join(ver_lines) + "\n").encode("utf-8")
    _write_bytes(card / "2017_G80_9_2_in_touch_USA.ver", ver_bytes, 0o644)

    _write_bytes(card / "Data" / "map.bin", b"\x00\x01\x02\x03SYNTHETIC_MAP\n", 0o644)
    _write_bytes(card / "Documents" / "x" / "save.txt", b"user save data\n", 0o644)

    if args.magic:
        _write_bytes(card / "AppUpgrade.oem", b"#!/bin/sh\n# magic card marker\n", 0o644)
    if args.two_ver:
        _write_bytes(card / "extra.ver", b"+|1|XX.TST.SOP.10.001|GN|extra|1|0\n", 0o644)
    return 0


def cmd_prep_half_disarmed(args: argparse.Namespace) -> int:
    card = Path(args.card_dir)
    state_path = card / "g80apps" / ".installer" / "STATE"
    stash_xml = card / "g80apps" / ".installer" / "stash" / ".lge.upgrade.xml"
    if not state_path.is_file():
        sys.stderr.write(f"missing STATE: {state_path}\n")
        return 1
    if not stash_xml.is_file():
        sys.stderr.write(f"missing stashed xml: {stash_xml}\n")
        return 1

    lines = state_path.read_text(encoding="utf-8").splitlines()
    if not lines or not lines[0].startswith("state "):
        sys.stderr.write(f"unexpected STATE first line in {state_path}\n")
        return 1
    lines[0] = "state disarming"
    state_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    shutil.move(str(stash_xml), str(card / ".lge.upgrade.xml"))
    return 0


def _scan_tree(root: Path) -> Tuple[Set[str], Dict[str, Tuple[str, bool]]]:
    """Return (dir_relpaths, {file_relpath: (sha256, is_exec)})."""
    dirs_set: Set[str] = set()
    files_map: Dict[str, Tuple[str, bool]] = {}
    for walk_root, dirs, files in os.walk(root, followlinks=False):
        dirs.sort()
        files.sort()
        rel_root = Path(walk_root).relative_to(root)
        for d in dirs:
            p = Path(walk_root) / d
            rel = (rel_root / d).as_posix() if rel_root != Path(".") else d
            if p.is_symlink():
                dirs_set.add(rel + " (symlink)")
            else:
                dirs_set.add(rel)
        for fn in files:
            p = Path(walk_root) / fn
            rel = (rel_root / fn).as_posix() if rel_root != Path(".") else fn
            st = os.lstat(p)
            if not stat.S_ISREG(st.st_mode):
                files_map[rel] = ("NON_REGULAR", False)
                continue
            digest = hashlib.sha256(p.read_bytes()).hexdigest()
            is_exec = bool(st.st_mode & 0o111)
            files_map[rel] = (digest, is_exec)
    return dirs_set, files_map


def _normalize_state(data: bytes) -> Tuple[bytes, str, int]:
    """Strip the single 'armed ...' line and return (normalized_bytes, armed_suffix, armed_count)."""
    lines = data.decode("utf-8", errors="replace").splitlines(keepends=True)
    kept: List[str] = []
    armed_suffix = ""
    armed_count = 0
    for ln in lines:
        if ln.startswith("armed "):
            armed_count += 1
            if armed_count == 1:
                parts = ln.rstrip("\r\n").split(" ", 2)
                armed_suffix = parts[2] if len(parts) >= 3 else ""
                continue
        kept.append(ln)
    return "".join(kept).encode("utf-8"), armed_suffix, armed_count


def _diff_trees(dir_a: Path, dir_b: Path, *, strip_armed_line: bool) -> List[str]:
    dirs_a, files_a = _scan_tree(dir_a)
    dirs_b, files_b = _scan_tree(dir_b)
    diffs: List[str] = []

    for d in sorted(dirs_a ^ dirs_b):
        side = "only-A" if d in dirs_a else "only-B"
        diffs.append(f"{d}/({side})")

    all_files = sorted(set(files_a.keys()) | set(files_b.keys()))
    for rel in all_files:
        if rel not in files_a:
            diffs.append(f"{rel}(only-B)")
            continue
        if rel not in files_b:
            diffs.append(f"{rel}(only-A)")
            continue
        sha_a, exec_a = files_a[rel]
        sha_b, exec_b = files_b[rel]
        if exec_a != exec_b:
            diffs.append(f"{rel}(mode:{exec_a}!={exec_b})")
        if strip_armed_line and rel == "g80apps/.installer/STATE":
            norm_a, suf_a, cnt_a = _normalize_state((dir_a / rel).read_bytes())
            norm_b, suf_b, cnt_b = _normalize_state((dir_b / rel).read_bytes())
            if norm_a != norm_b or suf_a != suf_b or cnt_a != cnt_b or cnt_a > 1:
                diffs.append(f"{rel}(content)")
        elif sha_a != sha_b:
            diffs.append(f"{rel}(sha256)")
    return diffs


def cmd_compare(args: argparse.Namespace) -> int:
    dir_a = Path(args.dir_a)
    dir_b = Path(args.dir_b)
    diffs = _diff_trees(dir_a, dir_b, strip_armed_line=True)

    if args.unchanged:
        orig = Path(args.unchanged)
        for label, target in (("A-changed", dir_a), ("B-changed", dir_b)):
            for d in _diff_trees(orig, target, strip_armed_line=False):
                diffs.append(f"{label}:{d}")

    if diffs:
        print(", ".join(diffs[:20]))
        return 1
    return 0


def main() -> int:
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="cmd", required=True)

    ma = sub.add_parser("make-apps")
    ma.add_argument("platform_copy")

    mf = sub.add_parser("make-fixture")
    mf.add_argument("card_dir")
    mf.add_argument("--empty", action="store_true")
    mf.add_argument("--magic", action="store_true")
    mf.add_argument("--ours-no-state", default=None)
    mf.add_argument("--two-ver", action="store_true")

    phd = sub.add_parser("prep-half-disarmed")
    phd.add_argument("card_dir")

    cmp_p = sub.add_parser("compare")
    cmp_p.add_argument("dir_a")
    cmp_p.add_argument("dir_b")
    cmp_p.add_argument("--unchanged", default=None)

    args = p.parse_args()
    if args.cmd == "make-apps":
        return cmd_make_apps(args)
    if args.cmd == "make-fixture":
        return cmd_make_fixture(args)
    if args.cmd == "prep-half-disarmed":
        return cmd_prep_half_disarmed(args)
    if args.cmd == "compare":
        return cmd_compare(args)
    return 2


if __name__ == "__main__":
    sys.exit(main())
