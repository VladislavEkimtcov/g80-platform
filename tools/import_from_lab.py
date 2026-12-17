#!/usr/bin/env python3
"""Import g80-platform files from the g80_retromod pre-split tag."""

import argparse
import os
import stat
import subprocess
import sys
from pathlib import Path

MONOREPO = Path(os.environ.get("G80_LAB", "~/g80_retromod")).expanduser()
TAG = "pre-split"
TARGET_REPO = Path(__file__).resolve().parent.parent
TARGET_COL = "g80-platform"


def git_show(spec: str) -> bytes:
    """Return raw bytes for <spec> from the monorepo."""
    res = subprocess.run(
        ["git", "-C", str(MONOREPO), "show", spec],
        check=True,
        stdout=subprocess.PIPE,
    )
    return res.stdout


def load_tree_modes() -> dict[str, str]:
    """Read file modes from the tag's tree via git ls-tree -r."""
    res = subprocess.run(
        ["git", "-C", str(MONOREPO), "ls-tree", "-r", "-z", TAG],
        check=True,
        stdout=subprocess.PIPE,
    )
    modes: dict[str, str] = {}
    for entry in res.stdout.split(b"\0"):
        if not entry:
            continue
        meta, path_bytes = entry.split(b"\t", 1)
        mode = meta.decode("utf-8").split()[0]
        modes[path_bytes.decode("utf-8")] = mode
    return modes


def load_move_map() -> list[tuple[str, str]]:
    """Parse MOVE_MAP.tsv from pre-split tag and return (src, dst) for g80-platform."""
    raw = git_show(f"{TAG}:split/MOVE_MAP.tsv").decode("utf-8")
    rows: list[tuple[str, str]] = []
    for line in raw.splitlines():
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) < 3:
            raise ValueError(f"Malformed MOVE_MAP row: {line!r}")
        src, repo, dst = parts[0], parts[1], parts[2]
        if repo == TARGET_COL:
            rows.append((src, dst))
    return rows


def is_executable(path: Path) -> bool:
    """Return True if path has any executable bit set."""
    return bool(path.stat().st_mode & (stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH))


def verify(rows: list[tuple[str, str]], modes: dict[str, str]) -> int:
    """Verify all imported files match the tag bytes and executable mode."""
    mismatches = 0
    for src, dst in rows:
        dst_path = TARGET_REPO / dst
        if not dst_path.exists():
            print(f"MISSING: {dst}")
            mismatches += 1
            continue
        expected = git_show(f"{TAG}:{src}")
        actual = dst_path.read_bytes()
        if actual != expected:
            print(f"DIFFERENT: {dst}")
            mismatches += 1
            continue
        want_exec = modes.get(src) == "100755"
        if want_exec != is_executable(dst_path):
            print(f"MODE_MISMATCH: {dst} (expected exec={want_exec})")
            mismatches += 1

    if mismatches:
        print(f"Verification failed: {mismatches} issue(s) across {len(rows)} files.")
        return 1
    print(f"OK: {len(rows)} files verified.")
    return 0


def copy_files(rows: list[tuple[str, str]], modes: dict[str, str], force: bool) -> int:
    """Copy files from pre-split tag to TARGET_REPO, refusing overwrites unless forced."""
    conflicts: list[str] = []
    staged: list[tuple[str, str, bytes]] = []

    for src, dst in rows:
        data = git_show(f"{TAG}:{src}")
        dst_path = TARGET_REPO / dst
        if dst_path.exists() and not force:
            if dst_path.read_bytes() != data:
                conflicts.append(dst)
                continue
        staged.append((src, dst, data))

    if conflicts:
        for dst in conflicts:
            print(f"REFUSE_OVERWRITE (different bytes, pass --force): {dst}", file=sys.stderr)
        return 1

    for src, dst, data in staged:
        dst_path = TARGET_REPO / dst
        dst_path.parent.mkdir(parents=True, exist_ok=True)
        dst_path.write_bytes(data)
        mode = dst_path.stat().st_mode
        if modes.get(src) == "100755":
            os.chmod(dst_path, mode | 0o755)
        else:
            os.chmod(dst_path, mode & ~0o111)

    print(f"Copied {len(rows)} files.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Import g80-platform files from g80_retromod pre-split.")
    parser.add_argument("--check", action="store_true", help="Only verify files against pre-split.")
    parser.add_argument("--force", action="store_true", help="Overwrite existing files with different bytes.")
    args = parser.parse_args()

    rows = load_move_map()
    modes = load_tree_modes()

    if args.check:
        return verify(rows, modes)

    rc = copy_files(rows, modes, force=args.force)
    if rc != 0:
        return rc
    return verify(rows, modes)


if __name__ == "__main__":
    sys.exit(main())
