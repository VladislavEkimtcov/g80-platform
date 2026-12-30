#!/usr/bin/env python3
"""Generate deterministic test vectors in tests/vectors/index/ and tests/vectors/community/ (spec 91 sections 4, 5)."""

import copy
import json
import sys
from pathlib import Path
from typing import Any, Dict

G80CARD_PARENT = Path(__file__).resolve().parents[1]
REPO_ROOT = G80CARD_PARENT.parent
if str(G80CARD_PARENT) not in sys.path:
    sys.path.insert(0, str(G80CARD_PARENT))

from g80card.minisign import pubkey_text, sign

# Fixed test seeds for deterministic vector generation (NEVER use for real indexes).
TEST_SEED_HEX = "5a2b8c9d0e1f2a3b4c5d6e7f8091a2b3c4d5e6f708192a3b4c5d6e7f8091a2b3"
OTHER_SEED_HEX = "11223344556677889900aabbccddeeff00112233445566778899aabbccddeeff"
FIXED_TRUSTED_COMMENT = "timestamp:1765584000 file:index.json"
FIXED_UNTRUSTED_COMMENT = "TEST KEY - never sign a real index"


def _base_index() -> Dict[str, Any]:
    return {
        "format": 1,
        "name": "G80 Test Source",
        "maintainer": "G80 Test Maintainer",
        "updated": "2026-12-13T00:00:00Z",
        "packages": [
            {
                "id": "g80.core",
                "name": "G80 Core",
                "version": "1.5.0",
                "type": "system",
                "url": "https://example.invalid/g80-source/g80.core-1.5.0.g80pkg",
                "sha256": "a" * 64,
                "size": 1048576,
                "cars": ["DH.USA.SOP.10.031"],
                "media": ["sd"],
                "description": "G80 platform core bundle",
            },
            {
                "id": "carplay",
                "name": "CarPlay",
                "version": "1.1.0",
                "type": "app",
                "url": "https://example.invalid/g80-app-carplay/carplay-1.1.0.g80pkg",
                "sha256": "b" * 64,
                "size": 700000,
                "requires": {"core": ">=1.4.0"},
                "cars": ["DH.USA.SOP.10.031"],
                "media": ["sd"],
                "description": "CarPlay receiver",
                "icon_url": "https://example.invalid/g80-app-carplay/icon.png",
            },
            {
                "id": "carplay",
                "name": "CarPlay",
                "version": "1.2.0",
                "type": "app",
                "url": "https://example.invalid/g80-app-carplay/carplay-1.2.0.g80pkg",
                "sha256": "c" * 64,
                "size": 734003,
                "requires": {"core": ">=1.5.0"},
                "cars": ["DH.USA.SOP.10.031"],
                "media": ["sd"],
                "description": "CarPlay receiver",
                "icon_url": "https://example.invalid/g80-app-carplay/icon.png",
            },
        ],
    }


def _json_bytes(obj: Dict[str, Any]) -> bytes:
    return (json.dumps(obj, indent=2) + "\n").encode("utf-8")


def _write_case(
    case_dir: Path,
    index_bytes: bytes,
    sig_text: str,
    pub_text: str,
) -> None:
    case_dir.mkdir(parents=True, exist_ok=True)
    (case_dir / "index.json").write_bytes(index_bytes)
    (case_dir / "index.json.minisig").write_text(sig_text, encoding="utf-8", newline="\n")
    (case_dir / "key.pub").write_text(pub_text, encoding="utf-8", newline="\n")


def generate_vectors(out_root: Path) -> None:
    """Generate all spec 91 section 4 test vectors into out_root."""
    seed = bytes.fromhex(TEST_SEED_HEX)
    other_seed = bytes.fromhex(OTHER_SEED_HEX)
    pub = pubkey_text(seed, untrusted_comment=FIXED_UNTRUSTED_COMMENT)

    out_root.mkdir(parents=True, exist_ok=True)
    (out_root / "test.seed.hex").write_text(
        f"# TEST KEY - never sign a real index\n{TEST_SEED_HEX}\n",
        encoding="utf-8",
        newline="\n",
    )
    (out_root / "test.pub").write_text(pub, encoding="utf-8", newline="\n")

    good_bytes = _json_bytes(_base_index())
    good_sig_ed_prehash = sign(
        seed,
        good_bytes,
        FIXED_TRUSTED_COMMENT,
        FIXED_UNTRUSTED_COMMENT,
        prehash=True,
    )
    _write_case(out_root / "good", good_bytes, good_sig_ed_prehash, pub)

    # Ed (raw, not prehashed) signature over the same good index.
    good_sig_ed_raw = sign(
        seed,
        good_bytes,
        FIXED_TRUSTED_COMMENT,
        FIXED_UNTRUSTED_COMMENT,
        prehash=False,
    )
    _write_case(out_root / "good_ed", good_bytes, good_sig_ed_raw, pub)

    # bad_sig: one byte of index.json changed after signing.
    tampered_bytes = good_bytes.replace(b"CarPlay receiver", b"XarPlay receiver", 1)
    assert len(tampered_bytes) == len(good_bytes) and tampered_bytes != good_bytes
    _write_case(out_root / "bad_sig", tampered_bytes, good_sig_ed_prehash, pub)

    # wrong_key: signed with a different test key than key.pub.
    wrong_sig = sign(
        other_seed,
        good_bytes,
        FIXED_TRUSTED_COMMENT,
        FIXED_UNTRUSTED_COMMENT,
        prehash=True,
    )
    _write_case(out_root / "wrong_key", good_bytes, wrong_sig, pub)

    # unknown_field: extra keys at top level and inside package entries (still good).
    unknown_obj = _base_index()
    unknown_obj["future_top_field"] = {"nested": [1, 2, 3]}
    unknown_obj["packages"][0]["future_pkg_field"] = "ignored-for-forward-compat"
    unknown_bytes = _json_bytes(unknown_obj)
    unknown_sig = sign(
        seed,
        unknown_bytes,
        FIXED_TRUSTED_COMMENT,
        FIXED_UNTRUSTED_COMMENT,
        prehash=True,
    )
    _write_case(out_root / "unknown_field", unknown_bytes, unknown_sig, pub)

    # bad_entry: http:// URL instead of https:// (valid signature, refused by parse).
    bad_entry_obj = copy.deepcopy(_base_index())
    bad_entry_obj["packages"][1]["url"] = (
        "http://example.invalid/g80-app-carplay/carplay-1.1.0.g80pkg"
    )
    bad_entry_bytes = _json_bytes(bad_entry_obj)
    bad_entry_sig = sign(
        seed,
        bad_entry_bytes,
        FIXED_TRUSTED_COMMENT,
        FIXED_UNTRUSTED_COMMENT,
        prehash=True,
    )
    _write_case(out_root / "bad_entry", bad_entry_bytes, bad_entry_sig, pub)

    # format2: format 2 refused ("this source needs a newer installer").
    format2_obj = copy.deepcopy(_base_index())
    format2_obj["format"] = 2
    format2_bytes = _json_bytes(format2_obj)
    format2_sig = sign(
        seed,
        format2_bytes,
        FIXED_TRUSTED_COMMENT,
        FIXED_UNTRUSTED_COMMENT,
        prehash=True,
    )
    _write_case(out_root / "format2", format2_bytes, format2_sig, pub)


def _base_community() -> Dict[str, Any]:
    key = pubkey_text(bytes.fromhex(OTHER_SEED_HEX)).splitlines()[1]
    return {
        "format": 1,
        "updated": "2026-12-30T00:00:00Z",
        "sources": [
            {
                "name": "Sam's G80 Apps",
                "maintainer": "Sam",
                "url": "https://sam.example.invalid/my-g80-source/",
                "repo": "https://github.com/sam/g80-app-weather",
                "pubkey": key,
                "description": "Weather and a trip notebook.",
            },
            {
                "name": "Alex's Apps",
                "maintainer": "Alex",
                "url": "https://alex.example.invalid/g80/",
                "repo": "https://github.com/alex/g80-apps",
                "pubkey": key,
                "description": "Games for the passenger.",
            },
        ],
    }


def generate_community_vectors(out_root: Path) -> None:
    """The list of third-party sources (spec 91 section 5), signed with the same TEST key."""
    seed = bytes.fromhex(TEST_SEED_HEX)
    pub = pubkey_text(seed, untrusted_comment=FIXED_UNTRUSTED_COMMENT)
    good = _base_community()
    empty = {**good, "sources": []}
    unknown = copy.deepcopy(good)
    unknown["future_top_field"] = 1
    unknown["sources"][0]["future_field"] = ["x"]
    bad_url = copy.deepcopy(good)
    bad_url["sources"][1]["url"] = "http://alex.example.invalid/g80/"
    bad_key = copy.deepcopy(good)
    bad_key["sources"][0]["pubkey"] = "bm90IGEga2V5"
    twice = copy.deepcopy(good)
    twice["sources"][1]["url"] = "https://SAM.example.invalid/my-g80-source/"
    cases = {"good": good, "empty": empty, "unknown_field": unknown, "bad_url": bad_url,
             "bad_key": bad_key, "listed_twice": twice, "format2": {**good, "format": 2}}
    for name, obj in cases.items():
        data = _json_bytes(obj)
        sig = sign(seed, data, "timestamp:1767052800 file:community.json", FIXED_UNTRUSTED_COMMENT)
        if name == "good":
            tampered = data.replace(b"Weather", b"Xeather", 1)
            _write_community(out_root / "bad_sig", tampered, sig, pub)
        _write_community(out_root / name, data, sig, pub)


def _write_community(case_dir: Path, data: bytes, sig: str, pub: str) -> None:
    case_dir.mkdir(parents=True, exist_ok=True)
    (case_dir / "community.json").write_bytes(data)
    (case_dir / "community.json.minisig").write_text(sig, encoding="utf-8", newline="\n")
    (case_dir / "key.pub").write_text(pub, encoding="utf-8", newline="\n")


def main(argv=None) -> int:
    args = sys.argv[1:] if argv is None else argv
    out_root = Path(args[0]) if args else REPO_ROOT / "tests" / "vectors" / "index"
    generate_vectors(out_root)
    generate_community_vectors(out_root.parent / "community")
    print(f"generated source index vectors in {out_root}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
