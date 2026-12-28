"""Card layout, arming, and state reporting (spec 70 sections 3-4, spec 90 section 3)."""

import ctypes
import datetime
import os
import re
import shutil
import stat
import sys
import zipfile
import zlib
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple, Union

from .pkg import PackageError, parse_semver, read_package, sha256_file


class CardError(Exception):
    """Raised on card validation/refusal/installation failure."""


class ReadBackError(CardError):
    """A file did not read back the bytes just written: the card (or the reader) is failing."""

    def __init__(self, path: Path, what: str) -> None:
        super().__init__(f"verification failed: {path} {what}")


DEFAULT_UPDATE_DIR = "~/Downloads/NaU/2017_G80_9_2_in_touch_USA"
OURS_MARKER = b"G80 Apps: checked installer"
G80CP_OFF_TEXT = "Apps off: with this card in, the factory SiriusXM Data app runs (spec 10 section 2)\n"
INSTALLER_KEEP_CARRY = ("stash", "STATE", "armed")
INSTALLER_PAYLOAD_ITEMS = ("manifest", "payload", "tree", "launcher.list", "guide", "tools")


def _sync_volume_native(path: Path) -> bool:
    """Flush the one volume that holds ``path`` and wait for it. False: this system has no such call, or it failed."""
    try:
        if sys.platform == "darwin":
            # SYNC_VOLUME_FULLSYNC (the device's own write cache, too) | SYNC_VOLUME_WAIT
            return ctypes.CDLL(None).sync_volume_np(os.fsencode(str(path)), 0x01 | 0x02) == 0
        if sys.platform.startswith("linux"):
            fd = os.open(str(path), os.O_RDONLY)
            try:
                return ctypes.CDLL(None).syncfs(fd) == 0
            finally:
                os.close(fd)
    except (OSError, AttributeError):
        pass
    return False


def sync_volume(path: Union[str, Path]) -> None:
    """Get everything written to the volume of ``path`` onto the device.

    Only that volume: os.sync() flushes every mounted one, and a slow or sleeping network drive on the computer
    then holds up each step of writing a card for 20 s to 2 min. os.sync() is left for a system or a file system
    without the per-volume call."""
    if not os.path.exists(path):
        return    # pulled out: nothing left to flush
    if not _sync_volume_native(Path(path)) and hasattr(os, "sync"):
        os.sync()


# The prefix of the temp file a write goes through. "._" names are the ones the card writer already skips and
# sweeps (AppleDouble files), so a temp file left by a power cut is never taken for a card file.
TEMP_PREFIX = "._g80w_"


def _write_raw(path: Path, data: bytes, mode: int) -> None:
    with open(path, "wb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    os.chmod(path, mode)


def _read_or_none(path: Path) -> Optional[bytes]:
    try:
        return path.read_bytes()
    except OSError:
        return None


def _write_file_plain(path: Path, data: bytes, mode: int = 0o644) -> None:
    """Copy-first write with plain Python I/O (no macOS xattrs or ._* files).

    The bytes go to a temp file beside the target, are fsynced and read back; only a copy that reads back the
    same replaces the target (one rename), and the target is read back once more. A power cut leaves the old
    file or the new one, never half of either. Spec 90 section 3.4 (card.copy_first in g80-installer).
    """
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.parent / (TEMP_PREFIX + path.name)
    if os.path.lexists(tmp):
        os.unlink(tmp)
    _write_raw(tmp, data, mode)
    if _read_or_none(tmp) != data:
        os.unlink(tmp)
        raise ReadBackError(path, "the copy read back different")
    try:
        os.replace(tmp, path)
    except OSError:
        if os.path.lexists(tmp):
            os.unlink(tmp)
        raise
    if _read_or_none(path) != data:
        raise ReadBackError(path, "read back different after it was put in place")


def write_file_copy_first(path: Union[str, Path], data: bytes, mode: int = 0o644) -> None:
    """Public form of the copy-first write (spec 90 section 3.4), for callers that write other card files."""
    _write_file_plain(Path(path), data, mode=mode)


def _move_verified(src: Path, dst: Path) -> None:
    """Move by copying: copy to the new place, read it back, and delete the original only when the copy equals
    it byte for byte. Never a bare rename or a cut-and-paste (spec 90 section 3.4)."""
    data = src.read_bytes()
    mode = 0o755 if (os.lstat(src).st_mode & 0o111) else 0o644
    _write_file_plain(dst, data, mode=mode)
    if _read_or_none(src) != data:
        raise ReadBackError(src, "changed while it was copied")
    os.unlink(src)
    if os.path.lexists(src):
        raise ReadBackError(src, "is still there after it was deleted")


def _tree_hashes(top: Path) -> Dict[str, str]:
    """Every file below top (but "._" files): path relative to top, with "/", to its sha256, read from the card."""
    out: Dict[str, str] = {}
    for dirpath, dirnames, filenames in os.walk(top):
        dirnames[:] = [d for d in dirnames if not d.startswith("._")]
        for fn in filenames:
            if fn.startswith("._"):
                continue
            full = Path(dirpath) / fn
            out[full.relative_to(top).as_posix()] = sha256_file(full)
    return out


def _tree_diff(got: Dict[str, str], want: Dict[str, str]) -> Optional[str]:
    """None when both trees hold the same files with the same bytes, else the first difference."""
    for k in sorted(want):
        if k not in got:
            return f"{k} missing"
        if got[k] != want[k]:
            return f"{k} differs"
    for k in sorted(got):
        if k not in want:
            return f"{k} not written"
    return None


def _copy_file_plain(src: Path, dst: Path, mode: Optional[int] = None) -> None:
    if mode is None:
        st = os.lstat(src)
        mode = 0o755 if (st.st_mode & 0o111) else 0o644
    _write_file_plain(dst, src.read_bytes(), mode=mode)


def _copy_tree_plain(src: Path, dst: Path) -> None:
    """Copy a file or directory tree using plain Python I/O."""
    st = os.lstat(src)
    if stat.S_ISREG(st.st_mode):
        _copy_file_plain(src, dst, 0o755 if (st.st_mode & 0o111) else 0o644)
        return
    if stat.S_ISDIR(st.st_mode):
        dst.mkdir(parents=True, exist_ok=True)
        for name in sorted(os.listdir(src)):
            if name.startswith("._"):
                continue
            _copy_tree_plain(src / name, dst / name)


def _warn(msg: str) -> None:
    sys.stderr.write(f"\n!!!!!!!! WARNING: {msg}\n\n")


def _is_ours(app_upgrade_path: Path) -> bool:
    if not app_upgrade_path.is_file():
        return False
    with open(app_upgrade_path, "rb") as f:
        head = f.read(400)
    return OURS_MARKER in head


def _parse_state_file(state_path: Path) -> Dict[str, object]:
    """Parse g80apps/.installer/STATE into structured fields."""
    info: Dict[str, object] = {
        "state": "",
        "action": "",
        "armed": "",
        "stash": [],  # list of (filename, sha256)
        "root": [],   # list of (filename, sha256)
    }
    if not state_path.is_file():
        return info

    for raw in state_path.read_text(encoding="utf-8", errors="replace").splitlines():
        parts = raw.split()
        if not parts:
            continue
        kw = parts[0]
        if kw == "state" and len(parts) >= 2 and not info["state"]:
            info["state"] = parts[1]
        elif kw == "action" and len(parts) >= 2 and not info["action"]:
            info["action"] = parts[1]
        elif kw == "armed" and len(parts) >= 2 and not info["armed"]:
            info["armed"] = " ".join(parts[1:])
        elif kw == "stash" and len(parts) >= 3:
            info["stash"].append((parts[1], parts[2]))  # type: ignore[attr-defined]
        elif kw == "root" and len(parts) >= 3:
            info["root"].append((parts[1], parts[2]))  # type: ignore[attr-defined]
    return info


def _bump_ver_str(version: str) -> str:
    head, last = version.rsplit(".", 1)
    return "%s.%0*d" % (head, len(last), int(last) + 1)


def bump_upgrade_version_text(text: str) -> Tuple[str, str, str]:
    """Raise <version> and matching <versionCountry> in .lge.upgrade.xml by one (tools/bump_upgrade_version.py)."""
    m = re.search(r"<version>([^<]+)</version>", text)
    if not m or not re.search(r"\.\d+$", m.group(1)):
        raise CardError("no usable <version> in .lge.upgrade.xml")
    old = m.group(1)
    new = _bump_ver_str(old)
    out = text
    for tag in ("version", "versionCountry"):
        out = re.sub(
            r"<%s>%s</%s>" % (tag, re.escape(old), tag),
            "<%s>%s</%s>" % (tag, new, tag),
            out,
        )
    return out, old, new


def bump_upgrade_version_file(path: Union[str, Path]) -> Tuple[str, str]:
    """Bump <version>/<versionCountry> in-place while preserving CRLF line ends."""
    p = Path(path)
    with open(p, "r", encoding="utf-8", newline="") as f:
        text = f.read()
    out, old, new = bump_upgrade_version_text(text)
    with open(p, "w", encoding="utf-8", newline="") as f:
        f.write(out)
        f.flush()
        os.fsync(f.fileno())
    return old, new


def compute_ver_crc_size(file_path: Union[str, Path]) -> Tuple[int, int, int]:
    """Compute (size, unsigned_crc32, signed_crc32) matching tools/update_checksum.py."""
    p = Path(file_path)
    if not p.is_file():
        raise CardError(f"file not found for checksum: {p}")
    size = p.stat().st_size
    crc = 0
    with open(p, "rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            crc = zlib.crc32(chunk, crc)
    signed_crc = crc - 0x100000000 if crc > 0x7FFFFFFF else crc
    return size, crc, signed_crc


def patch_ver_file(
    ver_path: Union[str, Path],
    target_filename: str,
    replacement_path: Union[str, Path],
) -> None:
    """Update CRC32 and size for target_filename in a .ver manifest (same format as tools/update_checksum.py)."""
    vp = Path(ver_path)
    if not vp.is_file():
        raise CardError(f".ver file not found: {vp}")

    size, _unsigned_crc, signed_crc = compute_ver_crc_size(replacement_path)
    lines: List[str] = []
    patched = False
    # newline="": keep every line ending exactly as the OEM file has it (LF), also on Windows, where text
    # mode would turn the whole file into CRLF for the car's update manager to read
    with open(vp, "r", encoding="utf-8", errors="ignore", newline="") as f:
        for line in f:
            body = line.rstrip("\r\n")
            parts = body.split("|")
            if len(parts) >= 5 and parts[1].endswith(target_filename):
                parts[3] = str(signed_crc)
                parts[4] = str(size)
                lines.append("|".join(parts) + line[len(body):])
                patched = True
            else:
                lines.append(line)

    if not patched:
        raise CardError(f"could not find entry for '{target_filename}' in {vp}")

    with open(vp, "w", encoding="utf-8", newline="") as f:
        f.writelines(lines)
        f.flush()
        os.fsync(f.fileno())


def _root_ver_files(root: Path) -> List[str]:
    return sorted(
        f
        for f in os.listdir(root)
        if not f.startswith(".") and f.endswith(".ver") and (root / f).is_file()
    )


def find_ver_file(update_dir: Union[str, Path]) -> Path:
    """The .ver of a factory update folder, whatever the car it is for.

    Hyundai names it after the package (2017_G80_9_2_in_touch_USA.ver, 2016_Genesis_9_2_in_touch_USA.ver, ...) and
    ships exactly one, so the folder says which name is right. None or several is refused, never guessed."""
    d = Path(update_dir)
    vers = _root_ver_files(d) if d.is_dir() else []
    if not vers:
        raise CardError(f"no .ver file in the update folder {d}")
    if len(vers) > 1:
        raise CardError(f"more than one .ver in the update folder {d} ({', '.join(vers)}): keep only this car's")
    return d / vers[0]


def _root_install_files(root: Path) -> List[str]:
    names: List[str] = []
    for candidate in ("AppUpgrade", ".lge.upgrade.xml"):
        if (root / candidate).is_file():
            names.append(candidate)
    names.extend(_root_ver_files(root))
    return sorted(names)


def card_state(card_root: Union[str, Path]) -> Dict[str, object]:
    """Inspect a card root and return structured state info (spec 90 section 3)."""
    root = Path(card_root)
    if not root.is_dir():
        raise CardError(f"no folder {card_root}")

    g_dir = root / "g80apps"
    i_dir = g_dir / ".installer"
    parsed = _parse_state_file(i_dir / "STATE")

    apps: List[str] = []
    if g_dir.is_dir():
        apps = sorted(
            name
            for name in os.listdir(g_dir)
            if not name.startswith(".") and (g_dir / name).is_dir()
        )

    stash_dir = i_dir / "stash"
    stash: List[str] = []
    if stash_dir.is_dir():
        stash = sorted(
            name
            for name in os.listdir(stash_dir)
            if not name.startswith("._") and (stash_dir / name).is_file()
        )

    return {
        "state": parsed["state"] or "none",
        "action": parsed["action"] or "none",
        "apps": apps,
        "stash": stash,
        "root": _root_install_files(root),
        "g80cp_off": os.path.lexists(root / "g80cp_off"),
    }


def format_state(info: Dict[str, object]) -> str:
    """Format card_state() output as spec 90 section 3 'key value' lines."""
    apps = info["apps"]
    stash = info["stash"]
    root_files = info["root"]
    lines = [
        f"state {info['state']}",
        f"action {info['action']}",
        f"apps {','.join(apps) if apps else 'none'}",
        f"stash {','.join(stash) if stash else 'none'}",
        f"root {','.join(root_files) if root_files else 'none'}",
        f"g80cp_off {'yes' if info['g80cp_off'] else 'no'}",
    ]
    return "\n".join(lines) + "\n"


def _default_repo_root() -> Optional[Path]:
    candidate = Path(__file__).resolve().parents[2]
    if (candidate / "core" / "install").is_dir() and (candidate / "specs").is_dir():
        return candidate
    return None


def _check_refused_root(root: Path, repo_root: Optional[Path]) -> None:
    resolved = root.resolve()
    abspath = Path(os.path.abspath(root))
    home = Path(os.path.expanduser("~"))
    bad = {Path("/"), home, home.resolve()}
    if repo_root is not None:
        bad.add(repo_root)
        bad.add(repo_root.resolve())
    for p in (abspath, resolved):
        if p in bad:
            raise CardError(f"refusing card root {root}")
        if repo_root is not None:
            for rr in (repo_root, repo_root.resolve()):
                apps_sub = rr / "apps"
                if apps_sub in p.parents or p == apps_sub:
                    raise CardError(f"refusing card root {root}")


def _extract_app_pkg(pkg_path: Path, dest_dir: Path) -> None:
    """Extract an app package's payload/ into dest_dir (g80apps.new/<id>/)."""
    dest_dir.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(pkg_path, "r") as zf:
        for info in zf.infolist():
            if not info.filename.startswith("payload/"):
                continue
            rel = info.filename[len("payload/"):]
            mode = 0o755 if ((info.external_attr >> 16) & 0o111) else 0o644
            _write_file_plain(dest_dir / rel, zf.read(info.filename), mode=mode)


def _extract_core_installer(core_pkg: Path, action: str, dest_installer: Path) -> bytes:
    """Extract core payload/installer/... for the given action and return AppUpgrade bytes."""
    manifest_entry = f"payload/installer/manifest.{action}"
    app_upgrade_bytes: Optional[bytes] = None
    manifest_found = False

    dest_installer.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(core_pkg, "r") as zf:
        for info in zf.infolist():
            name = info.filename
            if name == "payload/AppUpgrade":
                app_upgrade_bytes = zf.read(name)
                continue
            if not name.startswith("payload/installer/"):
                continue
            rel = name[len("payload/installer/"):]
            mode = 0o755 if ((info.external_attr >> 16) & 0o111) else 0o644

            if name == manifest_entry:
                _write_file_plain(dest_installer / "manifest", zf.read(name), mode=0o644)
                manifest_found = True
            elif rel.startswith("manifest."):
                continue
            elif rel.startswith("guide/") or rel.startswith("tools/"):
                _write_file_plain(dest_installer / rel, zf.read(name), mode=mode)
            elif rel.startswith("payload/"):
                if action != "stock":
                    _write_file_plain(dest_installer / rel, zf.read(name), mode=mode)
            elif rel.startswith("tree/") or rel == "launcher.list":
                if action == "install":
                    _write_file_plain(dest_installer / rel, zf.read(name), mode=mode)

    if app_upgrade_bytes is None:
        raise CardError(f"core package missing payload/AppUpgrade: {core_pkg}")
    if not manifest_found:
        raise CardError(f"core package missing {manifest_entry}: {core_pkg}")
    return app_upgrade_bytes


def install_card(
    card_root: Union[str, Path],
    *,
    core_pkg: Optional[Union[str, Path]] = None,
    arm: Optional[str] = None,
    update_dir: Optional[Union[str, Path]] = None,
    app_pkgs: Sequence[Union[str, Path]] = (),
    repo_root: Optional[Union[str, Path]] = None,
) -> Dict[str, object]:
    """Stage app/core packages onto a card and optionally arm it (spec 90 section 3)."""
    if arm is not None and arm not in ("install", "restore", "stock"):
        raise CardError(f"--arm takes install, restore or stock (got {arm!r})")
    if arm is not None and core_pkg is None:
        raise CardError("--arm requires --core <core.g80pkg>")

    root_in = Path(card_root)
    if not root_in.is_dir():
        raise CardError(f"no folder {card_root}")
    root = Path(os.path.abspath(root_in))

    rr = Path(repo_root) if repo_root is not None else _default_repo_root()
    _check_refused_root(root, rr)

    if os.path.lexists(root / "AppUpgrade.oem") or os.path.lexists(root / "g80mod" / "oem_stock"):
        raise CardError(f"{root} is a magic card (AppUpgrade.oem / g80mod/oem_stock): one card, one job")

    # Validate all packages BEFORE modifying anything on the card (spec 90 section 1).
    core_meta: Optional[Dict[str, object]] = None
    core_path: Optional[Path] = None
    if core_pkg is not None:
        core_path = Path(core_pkg)
        try:
            core_meta = read_package(core_path)
        except PackageError as exc:
            raise CardError(f"invalid core package {core_path}: {exc}") from exc
        if core_meta.get("type") != "system" or core_meta.get("id") != "g80.core":
            raise CardError(f"{core_path} is not a g80.core system package")
        if arm is not None:
            for key in ("shell", "launcher"):
                if not isinstance(core_meta.get(key), str) or not core_meta.get(key):
                    raise CardError(f"core package missing {key!r} version in package.json")
            files_obj = core_meta.get("files", {})
            if "payload/AppUpgrade" not in files_obj or f"payload/installer/manifest.{arm}" not in files_obj:
                raise CardError(f"core package missing AppUpgrade or manifest.{arm}")

    validated_apps: List[Tuple[Path, Dict[str, object]]] = []
    seen_app_ids = set()
    for ap in app_pkgs:
        ap_path = Path(ap)
        try:
            ap_meta = read_package(ap_path)
        except PackageError as exc:
            raise CardError(f"invalid app package {ap_path}: {exc}") from exc
        if ap_meta.get("type") != "app":
            raise CardError(f"{ap_path} is not an app package (type={ap_meta.get('type')!r})")
        aid = str(ap_meta["id"])
        if aid in seen_app_ids:
            raise CardError(f"duplicate app id {aid!r} in arguments")
        seen_app_ids.add(aid)
        if core_meta is not None:
            req = ap_meta.get("requires")
            if isinstance(req, dict) and "core" in req:
                req_ver = parse_semver(str(req["core"])[2:])
                core_ver = parse_semver(str(core_meta["version"]))
                if core_ver < req_ver:
                    raise CardError(
                        f"app {aid} requires core >={req['core'][2:]}, got {core_meta['version']}"
                    )
        validated_apps.append((ap_path, ap_meta))

    # ---------------------------------------------------------------- 0. inspect card as it is
    g_dir = root / "g80apps"
    i_dir = g_dir / ".installer"
    state_path = i_dir / "STATE"
    # A run cut off between the two renames of the g80apps/ swap leaves g80apps.old as the only copy of the apps
    # (and of the STATE that knows where the card's own files are): put it back, never delete it.
    g_old0 = root / "g80apps.old"
    if not os.path.lexists(g_dir) and g_old0.is_dir():
        os.replace(g_old0, g_dir)
        print("g80apps/ put back from g80apps.old (an earlier run stopped half way)")
    parsed_state = _parse_state_file(state_path)
    card_st = str(parsed_state["state"])
    print(f"card {root}: {card_st or 'not armed'}")

    if card_st == "disarming" and arm is None:
        _warn(
            "the card is HALF DISARMED (a power cut during the disarm on the car). Its root holds a mix of the card's\n"
            "own update files and ours. Run again with --arm install (re-arm, then install again in the car), or put the\n"
            "stashed files back by hand from g80apps/.installer/stash/ (STATE lists them with their sha256)."
        )

    if arm is not None and card_st in ("", "disarmed") and _is_ours(root / "AppUpgrade"):
        raise CardError(
            "the root AppUpgrade is our installer but the card has no armed STATE: it would be stashed as the card's own file. "
            "Put the card's factory AppUpgrade, .lge.upgrade.xml and .ver back first."
        )

    root_vers = _root_ver_files(root)
    if arm is not None and len(root_vers) > 1:
        raise CardError("more than one .ver at the card root")

    # Pre-check re-arm stash integrity and update-dir availability before writing anything.
    # Root files for a card with nothing to stash: an explicit --update-dir (or $G80_UPDATE_DIR) is used as the
    # frozen builder does; otherwise our own templates (T1.3, templates.py), made from the core's SUPPORTED line.
    explicit_update = update_dir if update_dir is not None else os.environ.get("G80_UPDATE_DIR")
    template_tmp: Optional[str] = None
    fallback_ver: Optional[Path] = None      # the update folder's .ver, for a card that has none of its own
    resolved_update_dir = Path(os.path.expanduser(str(explicit_update) if explicit_update else DEFAULT_UPDATE_DIR))
    if arm is not None:
        if card_st in ("", "disarmed"):
            # An old stash is deleted on a first arm only when every file in it is also at the card root, byte for
            # byte (the car put them back when it disarmed); otherwise it may be the only copy of the card's own
            # files: refused before anything changes.
            old_stash = i_dir / "stash"
            if old_stash.is_dir():
                for fn in sorted(os.listdir(old_stash)):
                    sp = old_stash / fn
                    if fn.startswith("._") or not sp.is_file():
                        continue
                    rp = root / fn
                    if not rp.is_file() or sha256_file(rp) != sha256_file(sp):
                        raise CardError(
                            f"stash/{fn} is not at the card root: the card's own {fn} would be lost; "
                            "restore it from the OEM card backup"
                        )
            will_have_xml = (root / ".lge.upgrade.xml").is_file()
            will_have_ver = len(root_vers) == 1
        else:
            stash_entries = list(parsed_state["stash"])  # type: ignore[arg-type]
            stash_dir = i_dir / "stash"
            for fn, expected_sha in stash_entries:
                sp = stash_dir / fn
                rp = root / fn
                if sp.is_file():
                    actual = sha256_file(sp)
                elif rp.is_file() and sha256_file(rp) == expected_sha:
                    actual = expected_sha
                else:
                    actual = ""
                if actual != expected_sha:
                    raise CardError(
                        f"stash/{fn} does not match STATE: the card's own {fn} is lost; restore it from the OEM card backup"
                    )
            stash_names = [fn for fn, _ in stash_entries]
            will_have_xml = ".lge.upgrade.xml" in stash_names
            will_have_ver = any(fn.endswith(".ver") for fn in stash_names)

        if (not will_have_xml or not will_have_ver) and not explicit_update:
            import atexit
            import tempfile
            from .templates import TemplateError, write_templates
            template_tmp = tempfile.mkdtemp(prefix="g80card_tpl")
            atexit.register(shutil.rmtree, template_tmp, True)     # also when a later step refuses the card
            try:
                resolved_update_dir = write_templates(core_path, template_tmp)
            except (TemplateError, KeyError, zipfile.BadZipFile) as exc:
                raise CardError(f"no root-file templates from the core package: {exc}") from exc
        if not will_have_xml and not (resolved_update_dir / ".lge.upgrade.xml").is_file():
            raise CardError(f"missing {resolved_update_dir / '.lge.upgrade.xml'}")
        if not will_have_ver:
            fallback_ver = find_ver_file(resolved_update_dir)

    if not validated_apps:
        _warn("no app is on the card (the launcher shows only Settings)")

    # ---------------------------------------------------------------- 4. g80apps/ swap
    docs_dir = root / "Documents"
    if not docs_dir.is_dir():
        docs_dir.mkdir(parents=True, exist_ok=True)

    g_new = root / "g80apps.new"
    g_old = root / "g80apps.old"
    if g_new.exists():
        shutil.rmtree(g_new)  # a half-built copy from a run that stopped: g80apps/ is whole
    if g_old.exists() and g_dir.is_dir():
        shutil.rmtree(g_old)  # the swap finished: g80apps/ is the newer one

    g_new.mkdir(parents=True, exist_ok=True)
    app_ids: List[str] = []
    for ap_path, ap_meta in validated_apps:
        aid = str(ap_meta["id"])
        _extract_app_pkg(ap_path, g_new / aid)
        app_ids.append(aid)

    i_new = g_new / ".installer"
    i_new.mkdir(parents=True, exist_ok=True)
    for keep in INSTALLER_KEEP_CARRY:
        src_keep = i_dir / keep
        if src_keep.exists():
            _copy_tree_plain(src_keep, i_new / keep)

    app_upgrade_bytes: Optional[bytes] = None
    if arm is not None:
        assert core_path is not None
        app_upgrade_bytes = _extract_core_installer(core_path, arm, i_new)
    elif i_dir.is_dir():
        for item in INSTALLER_PAYLOAD_ITEMS:
            src_item = i_dir / item
            if src_item.exists():
                _copy_tree_plain(src_item, i_new / item)

    sync_volume(root)
    # Copy first: the new folder is complete and read back (every file) before it takes the place of the old
    # one, and the old one is deleted only when the folder now in place is that new one, file for file;
    # otherwise the old one goes back.
    built = _tree_hashes(g_new)
    if g_dir.exists():
        os.replace(g_dir, g_old)
    os.replace(g_new, g_dir)
    sync_volume(root)
    diff = _tree_diff(_tree_hashes(g_dir), built)
    if diff is not None:
        if g_old.is_dir():
            os.replace(g_dir, g_new)
            os.replace(g_old, g_dir)
        raise ReadBackError(g_dir, f"is not what was written ({diff}); the earlier g80apps/ is back")
    if g_old.exists():
        shutil.rmtree(g_old)
    sync_volume(root)

    apps_label = " " + " ".join(app_ids) if app_ids else " (no apps)"
    print(f"g80apps/ on the card:{apps_label}")

    # ---------------------------------------------------------------- 5. arm
    if arm is not None:
        assert core_meta is not None and app_upgrade_bytes is not None
        stash_dir = i_dir / "stash"
        armed_dir = i_dir / "armed"
        stash_dir.mkdir(parents=True, exist_ok=True)

        stash_records: List[Tuple[str, str]] = []
        if card_st in ("", "disarmed"):
            if stash_dir.exists():
                shutil.rmtree(stash_dir)
            if armed_dir.exists():
                shutil.rmtree(armed_dir)
            stash_dir.mkdir(parents=True, exist_ok=True)

            to_stash = ["AppUpgrade", ".lge.upgrade.xml"] + _root_ver_files(root)
            for fname in to_stash:
                src_p = root / fname
                if not src_p.is_file():
                    continue
                dst_p = stash_dir / fname
                before = sha256_file(src_p)
                _move_verified(src_p, dst_p)
                after = sha256_file(dst_p)
                if after != before:
                    raise ReadBackError(dst_p, f"is not the card's own {fname}")
                stash_records.append((fname, after))
            sync_volume(root)
            stashed_str = " ".join(f for f, _ in stash_records)
            print(f"first arm: stashed {stashed_str}".rstrip())
        else:
            for fname, expected_sha in parsed_state["stash"]:  # type: ignore[attr-defined]
                sp = stash_dir / fname
                rp = root / fname
                if not sp.is_file() and rp.is_file() and sha256_file(rp) == expected_sha:
                    _move_verified(rp, sp)
                    print(f"re-arm: {fname} back into the stash")
                if not sp.is_file() or sha256_file(sp) != expected_sha:
                    raise CardError(
                        f"stash/{fname} does not match STATE: the card's own {fname} is lost; restore it from the OEM card backup"
                    )
                stash_records.append((fname, expected_sha))
            print("re-arm: stash kept")

        # The card's own .ver keeps its name. A card without one gets the update folder's; armed again, it keeps the name
        # it got the first time (a second .ver beside it would make the next arm refuse the card).
        sv = next((fn for fn, _ in stash_records if fn.endswith(".ver")), None)
        if sv is None:
            assert fallback_ver is not None      # looked up before anything was written
            sv = root_vers[0] if root_vers else fallback_ver.name
        stashed_xml = stash_dir / ".lge.upgrade.xml"
        if stashed_xml.is_file():
            _copy_file_plain(stashed_xml, root / ".lge.upgrade.xml", mode=0o644)
        else:
            _copy_file_plain(resolved_update_dir / ".lge.upgrade.xml", root / ".lge.upgrade.xml", mode=0o644)

        stashed_ver = stash_dir / sv
        if stashed_ver.is_file():
            _copy_file_plain(stashed_ver, root / sv, mode=0o644)
        else:
            assert fallback_ver is not None
            _copy_file_plain(fallback_ver, root / sv, mode=0o644)

        _old_v, new_v = bump_upgrade_version_file(root / ".lge.upgrade.xml")
        _write_file_plain(root / "AppUpgrade", app_upgrade_bytes, mode=0o755)
        patch_ver_file(root / sv, "AppUpgrade", root / "AppUpgrade")
        patch_ver_file(root / sv, ".lge.upgrade.xml", root / ".lge.upgrade.xml")

        shell_v = str(core_meta["shell"])
        launcher_v = str(core_meta["launcher"])
        stamp = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        state_lines = [
            "state armed",
            f"action {arm}",
            f"armed {stamp} shell {shell_v} launcher {launcher_v}",
        ]
        for fname, digest in stash_records:
            state_lines.append(f"stash {fname} {digest}")
        for fname in ("AppUpgrade", ".lge.upgrade.xml", sv):
            state_lines.append(f"root {fname} {sha256_file(root / fname)}")

        # copy first (temp file, read back, rename): a cut leaves the old STATE or the new one
        _write_file_plain(state_path, ("\n".join(state_lines) + "\n").encode("utf-8"), mode=0o644)

        if arm == "stock":
            _write_file_plain(root / "g80cp_off", G80CP_OFF_TEXT.encode("utf-8"), mode=0o644)

        sync_volume(root)
        print(f"armed for {arm}: Update offers {new_v}")

    if arm in ("install", "restore") and os.path.lexists(root / "g80cp_off"):
        os.unlink(root / "g80cp_off")
        print("removed g80cp_off (Apps no longer forced off by this card)")

    sync_volume(root)
    if template_tmp:
        shutil.rmtree(template_tmp, ignore_errors=True)
    return card_state(root)
