"""Package (.g80pkg) packing, reading, and validation (spec 90 section 1)."""

import hashlib
import json
import os
import re
import stat
import tempfile
import zipfile
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Sequence, Tuple, Union


class PackageError(Exception):
    """Raised when a package fails spec 90 section 1 rules or cannot be packed."""


APP_ID_RE = re.compile(r"^[a-z][a-z0-9_]{0,30}$")
SEMVER_RE = re.compile(r"^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
ALLOWED_MEDIA = ("sd", "usb")
MAX_CARD_PATH_LEN = 200
REPRO_TIMESTAMP = (1980, 1, 1, 0, 0, 0)


def sha256_bytes(data: bytes) -> str:
    """Return lowercase hex SHA-256 digest of bytes."""
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Union[str, Path]) -> str:
    """Return lowercase hex SHA-256 digest of a file."""
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def is_valid_app_id(app_id: object) -> bool:
    """Check spec 90 app id format."""
    return isinstance(app_id, str) and app_id.isascii() and APP_ID_RE.match(app_id) is not None


def is_valid_semver(version: object) -> bool:
    """Check strict MAJOR.MINOR.PATCH semver string."""
    return isinstance(version, str) and version.isascii() and SEMVER_RE.match(version) is not None


def parse_semver(version: str) -> Tuple[int, int, int]:
    """Parse MAJOR.MINOR.PATCH into integer tuple; raise PackageError if invalid."""
    if not is_valid_semver(version):
        raise PackageError(f"invalid semver version: {version!r}")
    m = SEMVER_RE.match(version)
    assert m is not None
    return int(m.group(1)), int(m.group(2)), int(m.group(3))


def _is_int(val: object) -> bool:
    return isinstance(val, int) and not isinstance(val, bool)


def _card_path_for_entry(pkg_type: str, pkg_id: str, entry: str) -> str:
    """Return the relative path this payload entry will have on the card."""
    rel = entry[len("payload/"):]
    if pkg_type == "app":
        return f"g80apps/{pkg_id}/{rel}"
    if rel == "AppUpgrade":
        return "AppUpgrade"
    if rel.startswith("installer/"):
        return "g80apps/.installer/" + rel[len("installer/"):]
    return f"g80apps/{rel}"


def _validate_entry_name(name: str) -> None:
    """Check spec 90 section 1 entry name rules."""
    if not name:
        raise PackageError("empty zip entry name")
    if not name.isascii():
        raise PackageError(f"non-ASCII entry name: {name!r}")
    if "\\" in name:
        raise PackageError(f"backslash in entry name: {name!r}")
    if name.startswith("/"):
        raise PackageError(f"leading slash in entry name: {name!r}")
    parts = name.split("/")
    if "" in parts:
        raise PackageError(f"empty path component in entry name: {name!r}")
    if ".." in parts or "." in parts:
        raise PackageError(f"disallowed '.' or '..' component in entry name: {name!r}")
    if any(p.startswith("._") for p in parts):
        raise PackageError(f"entry name component starts with '._': {name!r}")
    if name == "package.json" or name == "icon.png":
        return
    if name.startswith("payload/") and len(name) > len("payload/"):
        return
    raise PackageError(f"unexpected zip entry {name!r} (only package.json, icon.png, payload/ allowed)")


def _validate_zip_info(info: zipfile.ZipInfo) -> None:
    """Check regular-file-only rules on a ZipInfo entry."""
    _validate_entry_name(info.filename)
    if info.is_dir():
        raise PackageError(f"directory entry not allowed: {info.filename!r}")
    unix_mode = (info.external_attr >> 16) & 0o170000
    if unix_mode != 0 and unix_mode != stat.S_IFREG:
        raise PackageError(f"non-regular file entry {info.filename!r} (mode {oct(info.external_attr >> 16)})")
    if unix_mode == 0 and (info.external_attr & 0x10):
        raise PackageError(f"directory attribute set on entry {info.filename!r}")


def _validate_metadata(meta: object) -> Dict[str, object]:
    """Validate package.json schema per spec 90 section 1."""
    if not isinstance(meta, dict):
        raise PackageError("package.json must be a JSON object")

    if not _is_int(meta.get("format")) or meta.get("format") != 1:
        raise PackageError(f"package.json format must be 1, got {meta.get('format')!r}")

    pkg_type = meta.get("type")
    if pkg_type not in ("app", "system"):
        raise PackageError(f"package.json type must be 'app' or 'system', got {pkg_type!r}")

    pkg_id = meta.get("id")
    if pkg_type == "app":
        if not is_valid_app_id(pkg_id):
            raise PackageError(f"invalid app id {pkg_id!r}")
    else:
        if pkg_id != "g80.core":
            raise PackageError(f"system package id must be 'g80.core', got {pkg_id!r}")

    name = meta.get("name")
    if not isinstance(name, str) or not name.strip():
        raise PackageError("package.json name must be a non-empty string")

    version = meta.get("version")
    if not is_valid_semver(version):
        raise PackageError(f"package.json version must be MAJOR.MINOR.PATCH, got {version!r}")

    size_kb = meta.get("size_kb")
    if not _is_int(size_kb) or size_kb < 0:
        raise PackageError(f"package.json size_kb must be a non-negative integer, got {size_kb!r}")

    if "min_free_mb" in meta:
        mf = meta["min_free_mb"]
        if not _is_int(mf) or mf < 0:
            raise PackageError(f"package.json min_free_mb must be a non-negative integer, got {mf!r}")

    if "requires" in meta:
        req = meta["requires"]
        if not isinstance(req, dict):
            raise PackageError("package.json requires must be an object")
        for k, v in req.items():
            if not isinstance(k, str) or not isinstance(v, str) or not v.startswith(">="):
                raise PackageError(f"package.json requires entry {k!r}: {v!r} must use '>='")
            parse_semver(v[2:])

    if "cars" in meta:
        cars = meta["cars"]
        if not isinstance(cars, list) or not all(isinstance(c, str) for c in cars):
            raise PackageError("package.json cars must be a list of strings")

    if "media" in meta:
        media = meta["media"]
        if (
            not isinstance(media, list)
            or not media
            or not all(isinstance(m, str) and m in ALLOWED_MEDIA for m in media)
        ):
            raise PackageError(f"package.json media must be a non-empty subset of {ALLOWED_MEDIA}")

    for opt_str in ("description", "maintainer", "homepage"):
        if opt_str in meta and not isinstance(meta[opt_str], str):
            raise PackageError(f"package.json {opt_str} must be a string")

    files = meta.get("files")
    if not isinstance(files, dict):
        raise PackageError("package.json files must be an object")
    for k, v in files.items():
        if not isinstance(k, str) or not k.startswith("payload/") or len(k) <= len("payload/"):
            raise PackageError(f"package.json files key must be 'payload/...', got {k!r}")
        if not isinstance(v, str) or SHA256_RE.match(v) is None:
            raise PackageError(f"package.json files[{k!r}] must be a 64-char hex sha256, got {v!r}")

    return meta


def read_package(pkg_path: Union[str, Path]) -> Dict[str, object]:
    """Validate a .g80pkg file against spec 90 section 1 and return parsed package.json."""
    path = Path(pkg_path)
    if not path.is_file():
        raise PackageError(f"package not found: {path}")

    try:
        zf = zipfile.ZipFile(path, "r")
    except (zipfile.BadZipFile, OSError) as exc:
        raise PackageError(f"cannot open zip {path}: {exc}") from exc

    with zf:
        infos = zf.infolist()
        seen = set()
        payload_infos: List[zipfile.ZipInfo] = []
        has_pkg_json = False

        for info in infos:
            if info.filename in seen:
                raise PackageError(f"duplicate zip entry: {info.filename!r}")
            seen.add(info.filename)
            _validate_zip_info(info)
            if info.filename == "package.json":
                has_pkg_json = True
            elif info.filename.startswith("payload/"):
                payload_infos.append(info)

        if not has_pkg_json:
            raise PackageError("missing package.json")

        try:
            raw_json = zf.read("package.json").decode("utf-8")
            meta_raw = json.loads(raw_json)
        except (UnicodeDecodeError, json.JSONDecodeError, zipfile.BadZipFile, RuntimeError) as exc:
            raise PackageError(f"invalid package.json: {exc}") from exc

        meta = _validate_metadata(meta_raw)
        pkg_type = str(meta["type"])
        pkg_id = str(meta["id"])
        files_map: Dict[str, str] = meta["files"]  # type: ignore[assignment]

        zip_payload_names = {i.filename for i in payload_infos}
        listed_names = set(files_map.keys())
        if zip_payload_names != listed_names:
            missing_in_zip = sorted(listed_names - zip_payload_names)
            unlisted_in_zip = sorted(zip_payload_names - listed_names)
            raise PackageError(
                f"payload/files mismatch: missing_in_zip={missing_in_zip[:3]}, unlisted={unlisted_in_zip[:3]}"
            )

        for info in payload_infos:
            card_path = _card_path_for_entry(pkg_type, pkg_id, info.filename)
            if len(card_path) >= MAX_CARD_PATH_LEN:
                raise PackageError(
                    f"card path exceeds {MAX_CARD_PATH_LEN - 1} chars ({len(card_path)}): {card_path!r}"
                )
            try:
                data = zf.read(info.filename)
            except (zipfile.BadZipFile, RuntimeError) as exc:
                raise PackageError(f"cannot read {info.filename!r}: {exc}") from exc
            digest = sha256_bytes(data)
            if digest != files_map[info.filename]:
                raise PackageError(
                    f"sha256 mismatch for {info.filename!r}: expected {files_map[info.filename]}, got {digest}"
                )

        if "icon.png" in seen:
            try:
                zf.read("icon.png")
            except (zipfile.BadZipFile, RuntimeError) as exc:
                raise PackageError(f"cannot read icon.png: {exc}") from exc

        return meta


def check_package(pkg_path: Union[str, Path]) -> Dict[str, object]:
    """Alias for read_package: validates every spec 90 section 1 rule."""
    return read_package(pkg_path)


def write_reproducible_zip(
    out_path: Union[str, Path],
    entries: Iterable[Tuple[str, bytes, bool]],
) -> None:
    """Write a deterministic zip (sorted entries, 1980-01-01, 0o100755/0o100644) atomically."""
    out = Path(out_path)
    out.parent.mkdir(parents=True, exist_ok=True)
    sorted_entries = sorted(entries, key=lambda item: item[0])

    fd, tmp_name = tempfile.mkstemp(prefix=".g80pkg.", suffix=".tmp", dir=str(out.parent))
    os.close(fd)
    try:
        with zipfile.ZipFile(tmp_name, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            for arcname, data, is_exec in sorted_entries:
                zi = zipfile.ZipInfo(filename=arcname, date_time=REPRO_TIMESTAMP)
                zi.compress_type = zipfile.ZIP_DEFLATED
                zi.create_system = 3
                mode = 0o100755 if is_exec else 0o100644
                zi.external_attr = (mode & 0xFFFF) << 16
                zf.writestr(zi, data)
        os.chmod(tmp_name, 0o644)
        os.replace(tmp_name, out)
    except Exception:
        if os.path.exists(tmp_name):
            os.unlink(tmp_name)
        raise


def _collect_app_files(build_dir: Path) -> List[Tuple[str, Path, bool]]:
    """Collect regular files from an app build folder using the frozen builder's filter."""
    results: List[Tuple[str, Path, bool]] = []
    for root, dirs, files in os.walk(build_dir, followlinks=False):
        rel_root = Path(root).relative_to(build_dir)
        # Prune excluded directories in-place so symlinks and excluded subtrees are skipped.
        kept_dirs = []
        for d in sorted(dirs):
            full_d = Path(root) / d
            if full_d.is_symlink():
                continue
            if d == "obj" or d.endswith(".dSYM") or d.startswith("."):
                continue
            if rel_root == Path(".") and d == "save":
                continue
            kept_dirs.append(d)
        dirs[:] = kept_dirs

        for fname in sorted(files):
            full_f = Path(root) / fname
            st = os.lstat(full_f)
            if not stat.S_ISREG(st.st_mode):
                continue
            if fname.endswith(".o") or fname.startswith("."):
                continue
            rel_path = (rel_root / fname).as_posix() if rel_root != Path(".") else fname
            is_exec = bool(st.st_mode & 0o111)
            results.append((rel_path, full_f, is_exec))

    results.sort(key=lambda item: item[0])
    return results


def _parse_csv_list(val: Union[str, Sequence[str]]) -> List[str]:
    if isinstance(val, str):
        return [x.strip() for x in val.split(",") if x.strip()]
    return [str(x).strip() for x in val if str(x).strip()]


def pack_app(
    build_dir: Union[str, Path],
    out_path: Union[str, Path],
    *,
    version: Optional[str] = None,
    media: Optional[Union[str, Sequence[str]]] = None,
    cars: Optional[Union[str, Sequence[str]]] = None,
    requires_core: Optional[str] = None,
    description: Optional[str] = None,
    maintainer: Optional[str] = None,
    homepage: Optional[str] = None,
) -> Dict[str, object]:
    """Pack an app build directory into a reproducible .g80pkg file. The keyword options override what
    app.json says (requires_core: 'X.Y.Z' -> requires {"core": ">=X.Y.Z"})."""
    bdir = Path(build_dir)
    if not bdir.is_dir():
        raise PackageError(f"app build directory does not exist: {bdir}")

    app_json_path = bdir / "app.json"
    if not app_json_path.is_file() or app_json_path.is_symlink():
        raise PackageError(f"missing app.json in {bdir}")

    try:
        app_meta = json.loads(app_json_path.read_text(encoding="utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError, OSError) as exc:
        raise PackageError(f"invalid app.json in {bdir}: {exc}") from exc

    if not isinstance(app_meta, dict):
        raise PackageError("app.json must be a JSON object")

    app_id = app_meta.get("id")
    if not is_valid_app_id(app_id):
        raise PackageError(f"invalid app id in app.json: {app_id!r}")

    app_name = app_meta.get("name")
    if not isinstance(app_name, str) or not app_name.strip():
        raise PackageError("app.json must have a non-empty string 'name'")

    if version is not None:
        if not is_valid_semver(version):
            raise PackageError(f"invalid --version {version!r} (expected MAJOR.MINOR.PATCH)")
        pkg_version = version
    else:
        raw_ver = app_meta.get("version")
        if raw_ver is None:
            pkg_version = "0.0.0"
        elif _is_int(raw_ver) and raw_ver >= 0:
            pkg_version = f"{raw_ver}.0.0"
        elif isinstance(raw_ver, str) and is_valid_semver(raw_ver):
            pkg_version = raw_ver
        else:
            raise PackageError(f"unsupported version in app.json: {raw_ver!r}")

    if media is not None:
        pkg_media = _parse_csv_list(media)
    elif "media" in app_meta:
        if not isinstance(app_meta["media"], list):
            raise PackageError("app.json media must be a list")
        pkg_media = [str(m) for m in app_meta["media"]]
    else:
        pkg_media = ["sd", "usb"]

    if not pkg_media or not all(m in ALLOWED_MEDIA for m in pkg_media):
        raise PackageError(f"invalid media {pkg_media!r} (allowed: sd, usb)")

    if cars is not None:
        pkg_cars = _parse_csv_list(cars)
    elif "cars" in app_meta:
        raw_cars = app_meta["cars"]
        if not isinstance(raw_cars, list) or not all(isinstance(c, str) for c in raw_cars):
            raise PackageError("app.json cars must be a list of strings")
        pkg_cars = list(raw_cars)
    else:
        pkg_cars = []

    raw_mf = app_meta.get("min_free_mb", 0)
    if isinstance(raw_mf, bool) or not isinstance(raw_mf, (int, float)) or raw_mf < 0:
        raise PackageError(f"invalid min_free_mb in app.json: {raw_mf!r}")
    min_free_mb = int(raw_mf)

    collected = _collect_app_files(bdir)
    if not collected:
        raise PackageError(f"no files found to pack in {bdir}")

    files_map: Dict[str, str] = {}
    entries: List[Tuple[str, bytes, bool]] = []
    total_bytes = 0

    for rel_path, full_f, is_exec in collected:
        arcname = f"payload/{rel_path}"
        _validate_entry_name(arcname)
        card_path = _card_path_for_entry("app", str(app_id), arcname)
        if len(card_path) >= MAX_CARD_PATH_LEN:
            raise PackageError(f"card path too long ({len(card_path)} >= {MAX_CARD_PATH_LEN}): {card_path!r}")
        data = full_f.read_bytes()
        total_bytes += len(data)
        files_map[arcname] = sha256_bytes(data)
        entries.append((arcname, data, is_exec))

    icon_path = bdir / "data" / "icon.png"
    if icon_path.is_file() and not icon_path.is_symlink():
        st = os.lstat(icon_path)
        if stat.S_ISREG(st.st_mode):
            entries.append(("icon.png", icon_path.read_bytes(), bool(st.st_mode & 0o111)))

    meta: Dict[str, object] = {
        "format": 1,
        "id": app_id,
        "name": app_name,
        "version": pkg_version,
        "type": "app",
        "cars": pkg_cars,
        "media": pkg_media,
        "size_kb": (total_bytes + 1023) // 1024,
        "min_free_mb": min_free_mb,
        "files": files_map,
    }
    if "requires" in app_meta:
        meta["requires"] = app_meta["requires"]
    if requires_core is not None:
        if not is_valid_semver(requires_core):
            raise PackageError(f"invalid --requires-core {requires_core!r} (expected MAJOR.MINOR.PATCH)")
        meta["requires"] = {"core": ">=" + requires_core}
    given = {"description": description, "maintainer": maintainer, "homepage": homepage}
    for opt_str in ("description", "maintainer", "homepage"):
        if given[opt_str] is not None:
            meta[opt_str] = given[opt_str]
        elif opt_str in app_meta and isinstance(app_meta[opt_str], str):
            meta[opt_str] = app_meta[opt_str]

    _validate_metadata(meta)
    pkg_json_bytes = (json.dumps(meta, indent=2, sort_keys=True) + "\n").encode("utf-8")
    entries.append(("package.json", pkg_json_bytes, False))

    write_reproducible_zip(out_path, entries)
    return check_package(out_path)
