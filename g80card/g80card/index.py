"""Source index parser, verifier, and version selector (spec 91 section 2)."""

import json
import re
from datetime import datetime, timedelta, timezone
from typing import Any, Dict, List, Optional, Set, Tuple, Union
from urllib.parse import urlsplit

from .minisign import verify as verify_minisig
from .pkg import ALLOWED_MEDIA, SHA256_RE, is_valid_app_id, is_valid_semver

ISO_UTC_RE = re.compile(
    r"^\d{4}-\d{2}-\d{2}[Tt]\d{2}:\d{2}:\d{2}(?:\.\d+)?(?:[Zz]|[+-]00:00)$"
)


def _is_int(val: object) -> bool:
    return isinstance(val, int) and not isinstance(val, bool)


def _parse_semver_value(version: object, rule: str) -> Tuple[int, int, int]:
    if not is_valid_semver(version):
        raise ValueError(f"{rule}: invalid semver {version!r}")
    major, minor, patch = str(version).split(".")
    return int(major), int(minor), int(patch)


def _validate_utc_timestamp(value: object) -> None:
    if not isinstance(value, str) or not ISO_UTC_RE.match(value):
        raise ValueError(f"rule 'updated': expected ISO-8601 UTC time, got {value!r}")
    norm = value.upper()
    if norm.endswith("Z"):
        norm = norm[:-1] + "+00:00"
    # Python 3.9/3.10 fromisoformat only accepts 0, 3, or 6 fractional digits.
    if "." in norm:
        head, tail = norm.split(".", 1)
        frac, tz = tail[:-6], tail[-6:]
        frac = (frac + "000000")[:6]
        norm = f"{head}.{frac}{tz}"
    try:
        dt = datetime.fromisoformat(norm)
    except ValueError as exc:
        raise ValueError(f"rule 'updated': invalid ISO-8601 UTC time {value!r}: {exc}") from exc
    if dt.tzinfo is None or dt.utcoffset() != timedelta(0):
        raise ValueError(f"rule 'updated': timestamp must be UTC, got {value!r}")


def _validate_https_url(value: object, rule: str, *, require_g80pkg: bool = False) -> None:
    if not isinstance(value, str) or not value.startswith("https://"):
        raise ValueError(f"{rule}: must be an https:// URL, got {value!r}")
    if any(ch.isspace() for ch in value):
        raise ValueError(f"{rule}: URL must not contain whitespace: {value!r}")
    parsed = urlsplit(value)
    if parsed.scheme != "https" or not parsed.netloc:
        raise ValueError(f"{rule}: invalid https:// URL {value!r}")
    if require_g80pkg and not value.endswith(".g80pkg"):
        raise ValueError(f"{rule}: package URL must end in .g80pkg, got {value!r}")


def _validate_package_entry(raw_entry: object, idx: int) -> Dict[str, Any]:
    if not isinstance(raw_entry, dict):
        raise ValueError(f"rule 'packages[{idx}]': entry must be a JSON object")

    pkg_type = raw_entry.get("type")
    if pkg_type not in ("app", "system"):
        raise ValueError(
            f"rule 'packages[{idx}].type': must be 'app' or 'system', got {pkg_type!r}"
        )

    pkg_id = raw_entry.get("id")
    if pkg_type == "app":
        if not is_valid_app_id(pkg_id):
            raise ValueError(f"rule 'packages[{idx}].id': invalid app id {pkg_id!r}")
    else:
        if pkg_id != "g80.core":
            raise ValueError(
                f"rule 'packages[{idx}].id': system package id must be 'g80.core', got {pkg_id!r}"
            )

    _parse_semver_value(raw_entry.get("version"), f"rule 'packages[{idx}].version'")

    _validate_https_url(
        raw_entry.get("url"),
        f"rule 'packages[{idx}].url'",
        require_g80pkg=True,
    )

    sha256 = raw_entry.get("sha256")
    if not isinstance(sha256, str) or SHA256_RE.match(sha256) is None:
        raise ValueError(
            f"rule 'packages[{idx}].sha256': must be 64 lower-case hex chars, got {sha256!r}"
        )

    size = raw_entry.get("size")
    if not _is_int(size) or size <= 0:
        raise ValueError(f"rule 'packages[{idx}].size': must be a positive integer, got {size!r}")

    if "requires" in raw_entry:
        req = raw_entry["requires"]
        if not isinstance(req, dict):
            raise ValueError(f"rule 'packages[{idx}].requires': must be an object")
        normalized_req: Dict[str, str] = {}
        for k, v in req.items():
            if not isinstance(k, str) or not isinstance(v, str) or not v.startswith(">="):
                raise ValueError(
                    f"rule 'packages[{idx}].requires': entry {k!r}: {v!r} must use '>=' semver"
                )
            _parse_semver_value(v[2:], f"rule 'packages[{idx}].requires[{k!r}]'")
            normalized_req[k] = v
    else:
        normalized_req = {}

    if "cars" in raw_entry:
        cars = raw_entry["cars"]
        if not isinstance(cars, list) or not all(isinstance(c, str) for c in cars):
            raise ValueError(f"rule 'packages[{idx}].cars': must be a list of strings")
        normalized_cars = list(cars)
    else:
        normalized_cars = []

    if "media" in raw_entry:
        media = raw_entry["media"]
        if (
            not isinstance(media, list)
            or not media
            or not all(isinstance(m, str) and m in ALLOWED_MEDIA for m in media)
        ):
            raise ValueError(
                f"rule 'packages[{idx}].media': must be a non-empty subset of {ALLOWED_MEDIA}"
            )
        normalized_media = list(media)
    else:
        normalized_media = list(ALLOWED_MEDIA)

    if "name" in raw_entry:
        pkg_name = raw_entry["name"]
        if not isinstance(pkg_name, str) or not pkg_name.strip():
            raise ValueError(f"rule 'packages[{idx}].name': must be a non-empty string")

    if "description" in raw_entry and not isinstance(raw_entry["description"], str):
        raise ValueError(f"rule 'packages[{idx}].description': must be a string")

    if "icon_url" in raw_entry:
        _validate_https_url(raw_entry["icon_url"], f"rule 'packages[{idx}].icon_url'")

    entry = dict(raw_entry)
    entry["requires"] = normalized_req
    entry["cars"] = normalized_cars
    entry["media"] = normalized_media
    return entry


def parse(text: Union[str, bytes]) -> Dict[str, Any]:
    """Parse and validate a source index JSON string against spec 91 section 2."""
    if isinstance(text, bytes):
        try:
            text_str = text.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ValueError(f"rule 'utf-8': invalid UTF-8 in index.json: {exc}") from exc
    elif isinstance(text, str):
        text_str = text
    else:
        raise ValueError("rule 'json': index text must be str or bytes")

    try:
        raw = json.loads(text_str)
    except json.JSONDecodeError as exc:
        raise ValueError(f"rule 'json': invalid JSON: {exc}") from exc

    if not isinstance(raw, dict):
        raise ValueError("rule 'json': index must be a JSON object")

    if "format" not in raw:
        raise ValueError("rule 'format': missing required field 'format'")
    fmt = raw["format"]
    if not _is_int(fmt) or fmt != 1:
        if _is_int(fmt) and fmt != 1:
            raise ValueError(f"rule 'format': this source needs a newer installer (format {fmt})")
        raise ValueError(f"rule 'format': must be integer 1, got {fmt!r}")

    name = raw.get("name")
    if not isinstance(name, str) or not name.strip():
        raise ValueError("rule 'name': must be a non-empty string")

    if "maintainer" in raw and not isinstance(raw["maintainer"], str):
        raise ValueError("rule 'maintainer': must be a string")

    _validate_utc_timestamp(raw.get("updated"))

    raw_packages = raw.get("packages")
    if not isinstance(raw_packages, list):
        raise ValueError("rule 'packages': must be a list")

    seen_versions: Set[Tuple[str, str]] = set()
    validated_packages: List[Dict[str, Any]] = []
    for idx, raw_entry in enumerate(raw_packages):
        entry = _validate_package_entry(raw_entry, idx)
        key = (str(entry["id"]), str(entry["version"]))
        if key in seen_versions:
            raise ValueError(
                f"rule 'unique (id, version)': duplicate entry for {key[0]!r} {key[1]!r}"
            )
        seen_versions.add(key)
        validated_packages.append(entry)

    result = dict(raw)
    result["packages"] = validated_packages
    return result


def verify_and_parse(
    index_bytes: bytes,
    minisig_text: str,
    pub_text: str,
) -> Dict[str, Any]:
    """Verify the minisign signature over index_bytes, then parse and validate index.json."""
    if not isinstance(index_bytes, (bytes, bytearray, memoryview)):
        raise ValueError("index_bytes must be bytes")
    raw_bytes = bytes(index_bytes)
    verify_minisig(raw_bytes, minisig_text, pub_text)
    return parse(raw_bytes)


def newest(
    index: Dict[str, Any],
    pkg_id: str,
    core_version: Union[str, Tuple[int, int, int]],
) -> Optional[Dict[str, Any]]:
    """Return the newest package entry for pkg_id whose requires.core holds for core_version."""
    if isinstance(core_version, tuple):
        if len(core_version) != 3 or not all(_is_int(x) and x >= 0 for x in core_version):
            raise ValueError(f"invalid core_version tuple: {core_version!r}")
        core_ver = core_version
    else:
        core_ver = _parse_semver_value(core_version, "core_version")

    packages = index.get("packages")
    if not isinstance(packages, list):
        raise ValueError("invalid parsed index: 'packages' must be a list")

    best_entry: Optional[Dict[str, Any]] = None
    best_ver: Optional[Tuple[int, int, int]] = None
    for entry in packages:
        if entry.get("id") != pkg_id:
            continue
        req = entry.get("requires", {})
        core_req = req.get("core")
        if core_req is not None:
            if not isinstance(core_req, str) or not core_req.startswith(">="):
                raise ValueError(f"invalid requires.core constraint: {core_req!r}")
            min_core = _parse_semver_value(core_req[2:], "requires.core")
            if core_ver < min_core:
                continue
        ver = _parse_semver_value(entry.get("version"), "package version")
        if best_ver is None or ver > best_ver:
            best_ver = ver
            best_entry = entry
    return best_entry
