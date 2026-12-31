"""Core bundle (g80.core) packager (spec 90 sections 2-3)."""

import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Dict, List, Optional, Tuple, Union

from .pkg import (
    PackageError,
    check_package,
    is_valid_semver,
    sha256_bytes,
    sha256_file,
    write_reproducible_zip,
)


class CorePackError(Exception):
    """Raised when pack-core fails host checks, firmware checks, or packaging."""


DEFAULT_FW_DIR = "~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked"

LOC_DIR = "/app/share/AppHomeMenu/localization"
IMG_DIR = "/app/share/images/AppHome/main"
QML_DIR = "/app/share/AppSettings/qml"
TARGETS: List[Tuple[str, str]] = [
    ("/app/bin/AppXMData", "AppXMData"),
    (f"{LOC_DIR}/DHAVN_AppHomeScreen_en.qm", "DHAVN_AppHomeScreen_en.qm"),
    (f"{LOC_DIR}/DHAVN_AppHomeScreen_es-na.qm", "DHAVN_AppHomeScreen_es-na.qm"),
    (f"{LOC_DIR}/DHAVN_AppHomeScreen_fr-na.qm", "DHAVN_AppHomeScreen_fr-na.qm"),
    (f"{IMG_DIR}/ico_home_180_sxmdata_n.png", "ico_home_180_sxmdata_n.png"),
    (f"{IMG_DIR}/ico_home_180_sxmdata_f.png", "ico_home_180_sxmdata_f.png"),
    (f"{IMG_DIR}/ico_home_180_sxmdata_p.png", "ico_home_180_sxmdata_p.png"),
    (f"{QML_DIR}/DHAVN_AppSettings_Sound_Surround.qml", "SurroundPane.qml"),
]

GUIDE_REL_PATHS = [
    "core/install/guide.py",
    "sdk/python/g80guide/x15_guide.py",
    "sdk/python/g80guide/x15_osd.py",
    "sdk/python/g80guide/x15_ask.py",
    "sdk/python/g80guide/x15_common.py",
]

SHELL_VERSION_RE = re.compile(r'^#define\s+SHELL_VERSION\s+"([^"]+)"', re.MULTILINE)
I386_ELF_RE = re.compile(r"ELF 32-bit LSB.*Intel 80386")


def _run(cmd: List[str], *, desc: str) -> subprocess.CompletedProcess:
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip()
        raise CorePackError(f"{desc} failed (exit {proc.returncode}): {detail}")
    return proc


def _check_i386_elf(path: Path) -> None:
    proc = _run(["file", str(path)], desc=f"file {path}")
    if I386_ELF_RE.search(proc.stdout) is None:
        raise CorePackError(f"{path} is not an i386 ELF (got: {proc.stdout.strip()})")


def _check_shell_needed(platform_root: Path, shell_bin: Path) -> None:
    toolchain = platform_root / "tools" / "toolchain.sh"
    if not toolchain.is_file():
        raise CorePackError(f"missing {toolchain}")
    proc = subprocess.run(
        ["bash", "-c", 'source "$1" && shell_needed_check "$2"', "_", str(toolchain), str(shell_bin)],
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip()
        raise CorePackError(f"{shell_bin}: wrong NEEDED libraries ({detail})")


def _read_shell_version(shell_core_h: Path) -> str:
    text = shell_core_h.read_text(encoding="utf-8")
    m = SHELL_VERSION_RE.search(text)
    if not m:
        raise CorePackError(f"SHELL_VERSION not found in {shell_core_h}")
    ver = m.group(1).strip()
    if not is_valid_semver(ver):
        raise CorePackError(f"invalid SHELL_VERSION {ver!r} in {shell_core_h}")
    return ver


def _read_launcher_version(version_file: Path) -> str:
    ver = version_file.read_text(encoding="utf-8").strip()
    if not is_valid_semver(ver):
        raise CorePackError(f"invalid launcher VERSION {ver!r} in {version_file}")
    return ver


def _parse_known_versions(kv_path: Path):
    """Parse known_versions.txt into raw lines, FACTORY rows, and PATCHED rows."""
    lines = kv_path.read_text(encoding="utf-8").splitlines()
    sup_fact_lines: List[str] = []
    factory_rows: List[Tuple[str, str, str]] = []
    patched_rows: Dict[str, Tuple[str, str, str, str]] = {}

    for line in lines:
        if line.startswith("SUPPORTED ") or line.startswith("FACTORY "):
            sup_fact_lines.append(line)
        parts = line.split()
        if not parts:
            continue
        if parts[0] == "FACTORY" and len(parts) >= 4:
            factory_rows.append((parts[1], parts[2], parts[3]))
        elif parts[0] == "PATCHED":
            p6 = line.split(None, 5)
            if len(p6) < 6:
                raise CorePackError(f"malformed PATCHED line in {kv_path}: {line!r}")
            _, target, digest, ver, msg_id, text = p6
            if target not in patched_rows:
                patched_rows[target] = (digest, ver, msg_id, text)

    return sup_fact_lines, factory_rows, patched_rows


def _check_firmware(
    rootfs: Path,
    qmp: Path,
    kv_path: Path,
    factory_rows: List[Tuple[str, str, str]],
    patched_rows: Dict[str, Tuple[str, str, str, str]],
    stage_dir: Path,
) -> None:
    app_xm = rootfs / "app" / "bin" / "AppXMData"
    if not app_xm.is_file():
        raise CorePackError(f"missing {app_xm}")

    for path_str, expected_sha, _ in factory_rows:
        target = rootfs / path_str.lstrip("/")
        if not target.is_file():
            raise CorePackError(f"missing firmware file {target}")
        got = sha256_file(target)
        if got != expected_sha:
            raise CorePackError(f"FACTORY {path_str}: {kv_path} says {expected_sha}, rootfs has {got}")

    def check_patched(row: int, path_str: str) -> None:
        expected_sha, _ver, msg_id, text = patched_rows[path_str]
        tmp_patched = stage_dir / f"patched.{row}.tmp"
        target = rootfs / path_str.lstrip("/")
        if not target.is_file():
            raise CorePackError(f"missing firmware file {target}")
        _run(
            [sys.executable, str(qmp), str(target), str(tmp_patched), msg_id, text],
            desc=f"qm_patch.py {path_str}",
        )
        got = sha256_file(tmp_patched)
        if tmp_patched.exists():
            tmp_patched.unlink()
        if got != expected_sha:
            raise CorePackError(
                f"PATCHED {path_str}: {kv_path} says {expected_sha}, qm_patch.py makes {got}"
            )

    # each patch takes ~15 s of pure Python in its own process: side by side
    with ThreadPoolExecutor(max_workers=4) as pool:
        for job in [pool.submit(check_patched, i, p) for i, p in enumerate(patched_rows)]:
            job.result()


def _build_manifest(
    action: str,
    sup_fact_lines: List[str],
    shell_v: str,
    launcher_v: str,
    patched_rows: Dict[str, Tuple[str, str, str, str]],
    payload_hashes: Dict[str, str],
) -> str:
    """Build manifest.<action> matching make_cartridge.sh section 3."""
    out: List[str] = [f"ACTION {action}"]
    out.extend(sup_fact_lines)
    if action == "install":
        out.append(f"VERSION shell {shell_v}")
        out.append(f"VERSION launcher {launcher_v}")
    if action != "stock":
        for target, rel_name in TARGETS:
            if target.endswith(".qm"):
                if target not in patched_rows:
                    raise CorePackError(f"no PATCHED line for {target} in known_versions.txt")
                digest, _ver, msg_id, text = patched_rows[target]
                out.append(f"PATCH {target} {digest} {msg_id} {text}")
            else:
                out.append(f"FILE {target} payload/{rel_name} {payload_hashes[rel_name]}")
                if target == "/app/bin/AppXMData":
                    out.append("SELFTEST /app/bin/AppXMData --selftest")
    if action == "install":
        for d in ("/usr_data/g80", "/usr_data/g80/log", "/usr_data/g80/state"):
            out.append(f"MKDIR {d} meego:meego 755")
        out.append("TREE /usr_data/g80/launcher tree/launcher launcher.list")
        for m in ("disabled", "disabled.once", "disabled.auto", "disabled.auto.last"):
            out.append(f"UNLINK /usr_data/g80/{m}")
    return "\n".join(out) + "\n"


def pack_core(
    platform_root: Union[str, Path],
    out_path: Union[str, Path],
    *,
    fw_dir: Optional[Union[str, Path]] = None,
) -> Dict[str, object]:
    """Build g80.core-<version>.g80pkg from a built g80-platform tree (spec 90 sections 2-3)."""
    root = Path(platform_root)
    if not root.is_dir():
        raise CorePackError(f"platform root does not exist: {root}")

    shell_bin = root / "build" / "shell" / "AppXMData"
    launcher_bin = root / "build" / "launcher" / "g80launcher"
    launcher_ver_file = root / "build" / "launcher" / "VERSION"
    sound_bin = root / "build" / "sound" / "g80-sound"
    surround_qml = root / "core" / "settings" / "SurroundPane.qml"
    launcher_assets = root / "build" / "launcher" / "assets"
    shell_core_h = root / "core" / "shell" / "shell_core.h"
    kv_path = root / "core" / "install" / "known_versions.txt"
    app_upgrade = root / "core" / "install" / "AppUpgrade"
    qmp = root / "tools" / "qm_patch.py"
    make_icon = root / "tools" / "make_icon.py"
    cardgen = root / "tools" / "cardgen.py"
    py26_lint = root / "sdk" / "python" / "g80guide" / "py26_lint.py"

    for req in (
        shell_bin,
        launcher_bin,
        launcher_ver_file,
        sound_bin,
        surround_qml,
        shell_core_h,
        kv_path,
        app_upgrade,
        qmp,
        make_icon,
        cardgen,
        py26_lint,
    ):
        if not req.is_file():
            raise CorePackError(f"missing required file: {req}")

    guide_sources = [root / rel for rel in GUIDE_REL_PATHS]
    for gf in guide_sources:
        if not gf.is_file():
            raise CorePackError(f"missing guide file: {gf}")

    # Host checks on built binaries & versions
    _check_i386_elf(shell_bin)
    _check_i386_elf(launcher_bin)
    _check_i386_elf(sound_bin)
    _check_shell_needed(root, shell_bin)

    shell_v = _read_shell_version(shell_core_h)
    launcher_v = _read_launcher_version(launcher_ver_file)
    sup_fact_lines, factory_rows, patched_rows = _parse_known_versions(kv_path)

    if fw_dir is not None:
        fw_base = Path(fw_dir).expanduser()
    else:
        fw_base = Path(os.environ.get("G80_FW_DIR") or os.path.expanduser(DEFAULT_FW_DIR))
    rootfs = fw_base / "rootfs"

    with tempfile.TemporaryDirectory(prefix="g80core.") as tmp:
        stage = Path(tmp)

        if rootfs.is_dir():
            _check_firmware(rootfs, qmp, kv_path, factory_rows, patched_rows, stage)
        else:
            print(f"firmware checks skipped (no rootfs at {rootfs})")

        # Stage installer payload in temporary directory so host tools (make_icon, cardgen, py26_lint) run on it.
        inst_dir = stage / "payload" / "installer"
        payload_dir = inst_dir / "payload"
        tree_launcher = inst_dir / "tree" / "launcher"
        guide_dir = inst_dir / "guide"
        tools_dir = inst_dir / "tools"
        for d in (payload_dir, tree_launcher, guide_dir, tools_dir):
            d.mkdir(parents=True, exist_ok=True)

        staged_app_upgrade = stage / "payload" / "AppUpgrade"
        shutil.copyfile(app_upgrade, staged_app_upgrade)
        os.chmod(staged_app_upgrade, 0o755)

        staged_shell = payload_dir / "AppXMData"
        shutil.copyfile(shell_bin, staged_shell)
        os.chmod(staged_shell, 0o755)
        shutil.copyfile(surround_qml, payload_dir / "SurroundPane.qml")
        os.chmod(payload_dir / "SurroundPane.qml", 0o644)

        _run([sys.executable, str(make_icon), str(payload_dir)], desc="make_icon.py")

        shutil.copyfile(qmp, tools_dir / "qm_patch.py")
        os.chmod(tools_dir / "qm_patch.py", 0o755 if (os.stat(qmp).st_mode & 0o111) else 0o644)

        shutil.copyfile(launcher_bin, tree_launcher / "g80launcher")
        os.chmod(tree_launcher / "g80launcher", 0o755)
        shutil.copyfile(sound_bin, tree_launcher / "g80-sound")
        os.chmod(tree_launcher / "g80-sound", 0o755)
        shutil.copyfile(launcher_ver_file, tree_launcher / "VERSION")
        os.chmod(tree_launcher / "VERSION", 0o644)
        if launcher_assets.is_dir():
            shutil.copytree(launcher_assets, tree_launcher / "assets")

        launcher_list = inst_dir / "launcher.list"
        _run(
            [sys.executable, str(cardgen), "listing", str(tree_launcher), str(launcher_list)],
            desc="cardgen.py listing",
        )

        staged_guide_files: List[Path] = []
        for gf in guide_sources:
            dst = guide_dir / gf.name
            shutil.copyfile(gf, dst)
            os.chmod(dst, 0o644)
            staged_guide_files.append(dst)

        payload_hashes: Dict[str, str] = {}
        for _, rel_name in TARGETS:
            if rel_name.endswith(".qm"):
                continue
            p = payload_dir / rel_name
            if not p.is_file():
                raise CorePackError(f"missing staged payload file {p}")
            payload_hashes[rel_name] = sha256_file(p)

        manifests: Dict[str, str] = {}
        for action in ("install", "restore", "stock"):
            m_text = _build_manifest(
                action, sup_fact_lines, shell_v, launcher_v, patched_rows, payload_hashes
            )
            (inst_dir / f"manifest.{action}").write_bytes(m_text.encode("utf-8"))
            manifests[action] = m_text

        # Host checks on staged files
        _run(["bash", "-n", str(staged_app_upgrade)], desc="AppUpgrade bash -n")
        lint_proc = _run(
            [sys.executable, str(py26_lint), *[str(p) for p in staged_guide_files]],
            desc="py26_lint.py",
        )
        lint_lines = [ln.strip() for ln in lint_proc.stdout.splitlines() if ln.strip()]
        if not lint_lines or "py26_lint PASS" not in lint_lines[-1]:
            raise CorePackError(f"py26 lint of guide files failed: {lint_proc.stdout}")

        _run(
            [sys.executable, str(cardgen), "verify", str(tree_launcher), str(launcher_list)],
            desc="cardgen.py verify",
        )
        if "SELFTEST /app/bin/AppXMData --selftest" not in manifests["install"].splitlines():
            raise CorePackError("SELFTEST line missing from manifest.install")

        # Collect all files under stage/payload/ into zip entries
        payload_root = stage / "payload"
        entries: List[Tuple[str, bytes, bool]] = []
        files_map: Dict[str, str] = {}
        total_bytes = 0

        for walk_root, dirs, files in os.walk(payload_root, followlinks=False):
            dirs.sort()
            for fn in sorted(files):
                full = Path(walk_root) / fn
                st = os.lstat(full)
                if not stat.S_ISREG(st.st_mode):
                    raise CorePackError(f"non-regular file in core stage: {full}")
                arcname = full.relative_to(stage).as_posix()
                data = full.read_bytes()
                total_bytes += len(data)
                files_map[arcname] = sha256_bytes(data)
                entries.append((arcname, data, bool(st.st_mode & 0o111)))

        meta: Dict[str, object] = {
            "format": 1,
            "id": "g80.core",
            "name": "G80 Core",
            "version": launcher_v,
            "type": "system",
            "shell": shell_v,
            "launcher": launcher_v,
            "media": ["sd", "usb"],
            "size_kb": (total_bytes + 1023) // 1024,
            "min_free_mb": 0,
            "files": files_map,
        }
        pkg_json_bytes = (json.dumps(meta, indent=2, sort_keys=True) + "\n").encode("utf-8")
        entries.append(("package.json", pkg_json_bytes, False))

        write_reproducible_zip(out_path, entries)
        try:
            return check_package(out_path)
        except PackageError as exc:
            raise CorePackError(f"packed core failed validation: {exc}") from exc
