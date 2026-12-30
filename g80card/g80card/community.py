"""The list of third-party sources, community.json (spec 91 section 5): parser and verifier."""

import json
from typing import Any, Dict, List, Set, Union
from urllib.parse import urlsplit

from .index import _is_int, _validate_https_url, _validate_utc_timestamp
from .minisign import MinisignError, UNTRUSTED_PREFIX, parse_pubkey, verify as verify_minisig

MAX_TEXT = {"name": 60, "maintainer": 60, "description": 200}


def pubkey_text_from_line(line: str) -> str:
    """The two-line .pub text for a list entry's `pubkey` (the key file's base64 line)."""
    return f"{UNTRUSTED_PREFIX}minisign public key\n{line}\n"


def _entry(raw: object, idx: int) -> Dict[str, Any]:
    at = f"rule 'sources[{idx}]"
    if not isinstance(raw, dict):
        raise ValueError(f"{at}': entry must be a JSON object")
    for field, limit in MAX_TEXT.items():
        val = raw.get(field)
        if not isinstance(val, str) or not val.strip():
            raise ValueError(f"{at}.{field}': must be a non-empty string")
        if len(val) > limit or any(ord(ch) < 32 or ord(ch) == 127 for ch in val):
            raise ValueError(f"{at}.{field}': at most {limit} characters, on one line")
    _validate_https_url(raw.get("url"), f"{at}.url'")
    url = str(raw["url"])
    if not url.endswith("/") or "?" in url or "#" in url:
        raise ValueError(f"{at}.url': must be the source's base address, ending in '/'")
    _validate_https_url(raw.get("repo"), f"{at}.repo'")
    key = raw.get("pubkey")
    if not isinstance(key, str) or not key or any(ch.isspace() for ch in key):
        raise ValueError(f"{at}.pubkey': must be the base64 line of the source's .pub file")
    try:
        parse_pubkey(pubkey_text_from_line(key))
    except MinisignError as exc:
        raise ValueError(f"{at}.pubkey': {exc}") from exc
    return dict(raw)


def parse(text: Union[str, bytes]) -> Dict[str, Any]:
    """Parse and validate community.json. One bad entry refuses the whole list, as in index.json."""
    try:
        raw = json.loads(text.decode("utf-8") if isinstance(text, bytes) else text)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError(f"rule 'json': invalid JSON: {exc}") from exc
    if not isinstance(raw, dict):
        raise ValueError("rule 'json': the list must be a JSON object")
    fmt = raw.get("format")
    if not _is_int(fmt):
        raise ValueError(f"rule 'format': must be integer 1, got {fmt!r}")
    if fmt != 1:
        raise ValueError(f"rule 'format': this list needs a newer installer (format {fmt})")
    _validate_utc_timestamp(raw.get("updated"))
    entries = raw.get("sources")
    if not isinstance(entries, list):
        raise ValueError("rule 'sources': must be a list")
    seen: Set[str] = set()
    out: List[Dict[str, Any]] = []
    for idx, item in enumerate(entries):
        entry = _entry(item, idx)
        parts = urlsplit(entry["url"])
        key = parts.netloc.lower() + parts.path  # host names ignore case, paths do not
        if key in seen:
            raise ValueError(f"rule 'unique url': {entry['url']} is listed twice")
        seen.add(key)
        out.append(entry)
    result = dict(raw)
    result["sources"] = out
    return result


def verify_and_parse(data: bytes, minisig_text: str, pub_text: str) -> Dict[str, Any]:
    """Verify the default source's signature over community.json, then parse it."""
    verify_minisig(bytes(data), minisig_text, pub_text)
    return parse(bytes(data))
