#!/usr/bin/env python3
"""Unit, vector, and CLI tests for Ed25519, minisign, and source index (spec 91)."""

import copy
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

G80CARD_PARENT = Path(__file__).resolve().parents[1]
REPO_ROOT = G80CARD_PARENT.parent
if str(G80CARD_PARENT) not in sys.path:
    sys.path.insert(0, str(G80CARD_PARENT))
if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from g80card import (
    MinisignError,
    ed25519_public,
    ed25519_sign,
    ed25519_verify,
    key_id_for_public,
    newest_index_package,
    parse_community,
    parse_index,
    parse_minisig,
    pubkey_text,
    sign_minisig,
    verify_and_parse_community,
    verify_and_parse_index,
    verify_minisig,
)
from make_index_vectors import generate_community_vectors, generate_vectors


VECTORS_DIR = REPO_ROOT / "tests" / "vectors" / "index"


def _valid_index():
    return {
        "format": 1,
        "name": "G80 Apps",
        "maintainer": "Test",
        "updated": "2026-12-13T00:00:00Z",
        "packages": [
            {
                "id": "carplay",
                "name": "CarPlay",
                "version": "1.2.0",
                "type": "app",
                "url": "https://example.invalid/carplay-1.2.0.g80pkg",
                "sha256": "0" * 64,
                "size": 12345,
                "requires": {"core": ">=1.5.0"},
                "cars": ["DH.USA.SOP.10.031"],
                "media": ["sd"],
                "description": "CarPlay app",
                "icon_url": "https://example.invalid/icon.png",
            }
        ],
    }


class TestEd25519(unittest.TestCase):
    def test_rfc8032_section_7_1_vectors(self):
        vectors = [
            # TEST 1 (empty message)
            (
                "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
                "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
                "",
                "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
            ),
            # TEST 2 (1-byte message 0x72)
            (
                "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
                "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
                "72",
                "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
                "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
            ),
            # TEST 3 (2-byte message 0xaf82)
            (
                "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
                "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
                "af82",
                "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
                "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a",
            ),
        ]
        for idx, (seed_h, pub_h, msg_h, sig_h) in enumerate(vectors, 1):
            with self.subTest(vector=f"TEST {idx}"):
                seed = bytes.fromhex(seed_h)
                want_pub = bytes.fromhex(pub_h)
                msg = bytes.fromhex(msg_h)
                want_sig = bytes.fromhex(sig_h)

                pub = ed25519_public(seed)
                self.assertIsInstance(pub, bytes)
                self.assertEqual(pub, want_pub)

                sig = ed25519_sign(seed, msg)
                self.assertIsInstance(sig, bytes)
                self.assertEqual(sig, want_sig)

                self.assertTrue(ed25519_verify(pub, msg, sig))
                self.assertFalse(ed25519_verify(pub, msg + b"\x00", sig))

    def test_verify_malformed_inputs_never_raise(self):
        seed = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
        pub = ed25519_public(seed)
        sig = ed25519_sign(seed, b"hello")

        # Non-bytes / wrong lengths
        self.assertFalse(ed25519_verify(None, b"hello", sig))  # type: ignore[arg-type]
        self.assertFalse(ed25519_verify(pub, None, sig))  # type: ignore[arg-type]
        self.assertFalse(ed25519_verify(pub, b"hello", None))  # type: ignore[arg-type]
        self.assertFalse(ed25519_verify("abc", b"hello", sig))  # type: ignore[arg-type]
        self.assertFalse(ed25519_verify(pub[:-1], b"hello", sig))
        self.assertFalse(ed25519_verify(pub + b"\x00", b"hello", sig))
        self.assertFalse(ed25519_verify(pub, b"hello", sig[:-1]))
        self.assertFalse(ed25519_verify(pub, b"hello", sig + b"\x00"))

        # Non-canonical y >= p in public key and R
        bad_point = (2**255 - 1).to_bytes(32, "little")
        self.assertFalse(ed25519_verify(bad_point, b"hello", sig))
        self.assertFalse(ed25519_verify(pub, b"hello", bad_point + sig[32:]))

        # Scalar s >= L (all 0xff bytes)
        self.assertFalse(ed25519_verify(pub, b"hello", sig[:32] + b"\xff" * 32))


class TestMinisign(unittest.TestCase):
    def setUp(self):
        self.seed = bytes.fromhex(
            "5a2b8c9d0e1f2a3b4c5d6e7f8091a2b3c4d5e6f708192a3b4c5d6e7f8091a2b3"
        )
        self.pub_txt = pubkey_text(self.seed)

    def test_roundtrip_prehash_and_raw(self):
        data = b'{"hello": "world"}\n'
        for prehash, want_alg in ((True, b"ED"), (False, b"Ed")):
            sig_txt = sign_minisig(
                self.seed,
                data,
                "timestamp:1765584000 file:index.json",
                "test signature",
                prehash=prehash,
            )
            parsed = parse_minisig(sig_txt)
            self.assertEqual(parsed.algorithm, want_alg)
            self.assertEqual(parsed.key_id, key_id_for_public(ed25519_public(self.seed)))
            trusted = verify_minisig(data, sig_txt, self.pub_txt)
            self.assertEqual(trusted, "timestamp:1765584000 file:index.json")

    def test_tampered_trusted_comment_fails(self):
        data = b"index payload"
        sig_txt = sign_minisig(
            self.seed,
            data,
            "timestamp:1765584000 file:index.json",
            "untrusted note",
        )
        lines = sig_txt.splitlines()
        # Changing untrusted comment keeps signature valid.
        ok_untrusted = "\n".join(
            ["untrusted comment: edited note", lines[1], lines[2], lines[3]]
        ) + "\n"
        self.assertEqual(
            verify_minisig(data, ok_untrusted, self.pub_txt),
            "timestamp:1765584000 file:index.json",
        )

        # Changing trusted comment MUST fail global signature check.
        tampered_trusted = "\n".join(
            [lines[0], lines[1], "trusted comment: timestamp:9999999999 file:index.json", lines[3]]
        ) + "\n"
        with self.assertRaises(MinisignError):
            verify_minisig(data, tampered_trusted, self.pub_txt)


class TestIndexParseAndNewest(unittest.TestCase):
    def test_valid_index_and_defaults(self):
        raw = {
            "format": 1,
            "name": "G80 Apps",
            "updated": "2026-12-13T12:34:56.123Z",
            "extra_top": 42,
            "packages": [
                {
                    "id": "demo",
                    "version": "1.0.0",
                    "type": "app",
                    "url": "https://example.invalid/demo-1.0.0.g80pkg",
                    "sha256": "a" * 64,
                    "size": 100,
                    "extra_pkg": {"k": "v"},
                }
            ],
        }
        parsed = parse_index(json.dumps(raw))
        self.assertEqual(parsed["extra_top"], 42)
        pkg = parsed["packages"][0]
        self.assertEqual(pkg["requires"], {})
        self.assertEqual(pkg["cars"], [])
        self.assertEqual(pkg["media"], ["sd", "usb"])
        self.assertEqual(pkg["extra_pkg"], {"k": "v"})

    def test_parse_rules_one_bad_index_per_rule(self):
        bad_cases = []

        # 1. Invalid JSON / non-object
        bad_cases.append(("invalid json", "{not json"))
        bad_cases.append(("non-object json", "[]"))

        # 2. format rules
        d = _valid_index()
        del d["format"]
        bad_cases.append(("missing format", json.dumps(d)))

        d = _valid_index()
        d["format"] = 2
        bad_cases.append(("newer installer", json.dumps(d)))

        d = _valid_index()
        d["format"] = True
        bad_cases.append(("format bool", json.dumps(d)))

        # 3. name rules
        d = _valid_index()
        d["name"] = "   "
        bad_cases.append(("empty name", json.dumps(d)))

        # 4. maintainer type
        d = _valid_index()
        d["maintainer"] = 123
        bad_cases.append(("non-string maintainer", json.dumps(d)))

        # 5. updated rules
        for label, bad_ts in (
            ("missing updated", None),
            ("non-utc offset", "2026-12-13T00:00:00+02:00"),
            ("naive timestamp", "2026-12-13T00:00:00"),
            ("invalid calendar date", "2026-02-30T00:00:00Z"),
        ):
            d = _valid_index()
            if bad_ts is None:
                del d["updated"]
            else:
                d["updated"] = bad_ts
            bad_cases.append((label, json.dumps(d)))

        # 6. packages list rule
        d = _valid_index()
        d["packages"] = {}
        bad_cases.append(("packages not list", json.dumps(d)))

        # 7. package entry not dict
        d = _valid_index()
        d["packages"] = ["bad"]
        bad_cases.append(("entry not object", json.dumps(d)))

        # 8. package type rule
        d = _valid_index()
        d["packages"][0]["type"] = "theme"
        bad_cases.append(("bad type", json.dumps(d)))

        # 9. package id rule (app & system)
        d = _valid_index()
        d["packages"][0]["id"] = "Bad-Id"
        bad_cases.append(("bad app id", json.dumps(d)))

        d = _valid_index()
        d["packages"][0]["id"] = "g80.core"
        bad_cases.append(("g80.core with app type", json.dumps(d)))

        d = _valid_index()
        d["packages"][0]["type"] = "system"
        d["packages"][0]["id"] = "other.core"
        bad_cases.append(("bad system id", json.dumps(d)))

        # 10. version semver
        d = _valid_index()
        d["packages"][0]["version"] = "01.2.0"
        bad_cases.append(("bad semver", json.dumps(d)))

        # 11. url https + .g80pkg
        d = _valid_index()
        d["packages"][0]["url"] = "http://example.invalid/carplay-1.2.0.g80pkg"
        bad_cases.append(("http url", json.dumps(d)))

        d = _valid_index()
        d["packages"][0]["url"] = "https://example.invalid/carplay-1.2.0.zip"
        bad_cases.append(("non-g80pkg url", json.dumps(d)))

        # 12. sha256 lower-case 64 hex
        d = _valid_index()
        d["packages"][0]["sha256"] = "A" * 64
        bad_cases.append(("uppercase sha256", json.dumps(d)))

        # 13. size positive int
        d = _valid_index()
        d["packages"][0]["size"] = 0
        bad_cases.append(("zero size", json.dumps(d)))

        d = _valid_index()
        d["packages"][0]["size"] = True
        bad_cases.append(("bool size", json.dumps(d)))

        # 14. requires
        d = _valid_index()
        d["packages"][0]["requires"] = {"core": "==1.5.0"}
        bad_cases.append(("bad requires op", json.dumps(d)))

        # 15. cars
        d = _valid_index()
        d["packages"][0]["cars"] = [123]
        bad_cases.append(("bad cars", json.dumps(d)))

        # 16. media
        d = _valid_index()
        d["packages"][0]["media"] = ["cd"]
        bad_cases.append(("bad media", json.dumps(d)))

        # 17. optional name / description / icon_url
        d = _valid_index()
        d["packages"][0]["name"] = ""
        bad_cases.append(("empty pkg name", json.dumps(d)))

        d = _valid_index()
        d["packages"][0]["description"] = 99
        bad_cases.append(("bad pkg description", json.dumps(d)))

        d = _valid_index()
        d["packages"][0]["icon_url"] = "http://example.invalid/icon.png"
        bad_cases.append(("http icon_url", json.dumps(d)))

        # 18. duplicate (id, version)
        d = _valid_index()
        d["packages"].append(copy.deepcopy(d["packages"][0]))
        bad_cases.append(("duplicate id+version", json.dumps(d)))

        for label, payload in bad_cases:
            with self.subTest(case=label):
                with self.assertRaises(ValueError):
                    parse_index(payload)

    def test_newest_helper(self):
        d = _valid_index()
        p1 = copy.deepcopy(d["packages"][0])
        p1["version"] = "1.0.0"
        p1["requires"] = {"core": ">=1.0.0"}
        p2 = copy.deepcopy(d["packages"][0])
        p2["version"] = "1.10.0"
        p2["requires"] = {"core": ">=1.8.0"}
        p3 = copy.deepcopy(d["packages"][0])
        p3["version"] = "1.9.0"
        p3["requires"] = {"core": ">=1.5.0"}
        d["packages"] = [p1, p2, p3]
        parsed = parse_index(json.dumps(d))

        self.assertEqual(newest_index_package(parsed, "carplay", "1.4.0")["version"], "1.0.0")
        self.assertEqual(newest_index_package(parsed, "carplay", "1.5.0")["version"], "1.9.0")
        self.assertEqual(newest_index_package(parsed, "carplay", "1.8.0")["version"], "1.10.0")
        self.assertIsNone(newest_index_package(parsed, "carplay", "0.9.0"))
        self.assertIsNone(newest_index_package(parsed, "missing", "2.0.0"))


class TestIndexVectorsAndCLI(unittest.TestCase):
    def test_vectors_match_generator_deterministically(self):
        with tempfile.TemporaryDirectory() as td:
            gen_dir = Path(td)
            generate_vectors(gen_dir)
            generated = sorted(p.relative_to(gen_dir) for p in gen_dir.rglob("*") if p.is_file())
            committed = sorted(
                p.relative_to(VECTORS_DIR) for p in VECTORS_DIR.rglob("*") if p.is_file()
            )
            self.assertEqual(generated, committed)
            for rel in committed:
                self.assertEqual(
                    (gen_dir / rel).read_bytes(),
                    (VECTORS_DIR / rel).read_bytes(),
                    f"vector file drifted: {rel}",
                )

    def test_all_vector_verdicts(self):
        def load_case(name: str):
            cdir = VECTORS_DIR / name
            return (
                (cdir / "index.json").read_bytes(),
                (cdir / "index.json.minisig").read_text(encoding="utf-8"),
                (cdir / "key.pub").read_text(encoding="utf-8"),
            )

        # good
        idx_b, sig_t, pub_t = load_case("good")
        parsed = verify_and_parse_index(idx_b, sig_t, pub_t)
        self.assertEqual(parsed["name"], "G80 Test Source")
        self.assertEqual(newest_index_package(parsed, "carplay", "1.4.0")["version"], "1.1.0")
        self.assertEqual(newest_index_package(parsed, "carplay", "1.5.0")["version"], "1.2.0")

        # good_ed (Ed non-prehashed)
        idx_b, sig_t, pub_t = load_case("good_ed")
        self.assertEqual(parse_minisig(sig_t).algorithm, b"Ed")
        parsed_ed = verify_and_parse_index(idx_b, sig_t, pub_t)
        self.assertEqual(parsed_ed["name"], "G80 Test Source")

        # unknown_field
        idx_b, sig_t, pub_t = load_case("unknown_field")
        parsed_unk = verify_and_parse_index(idx_b, sig_t, pub_t)
        self.assertIn("future_top_field", parsed_unk)

        # bad_sig
        idx_b, sig_t, pub_t = load_case("bad_sig")
        with self.assertRaises(MinisignError):
            verify_and_parse_index(idx_b, sig_t, pub_t)

        # wrong_key
        idx_b, sig_t, pub_t = load_case("wrong_key")
        with self.assertRaises(MinisignError):
            verify_and_parse_index(idx_b, sig_t, pub_t)

        # bad_entry (signature valid, parse refuses http://)
        idx_b, sig_t, pub_t = load_case("bad_entry")
        verify_minisig(idx_b, sig_t, pub_t)
        with self.assertRaises(ValueError):
            verify_and_parse_index(idx_b, sig_t, pub_t)

        # format2 (signature valid, parse refuses with newer installer message)
        idx_b, sig_t, pub_t = load_case("format2")
        verify_minisig(idx_b, sig_t, pub_t)
        with self.assertRaises(ValueError) as ctx:
            verify_and_parse_index(idx_b, sig_t, pub_t)
        self.assertIn("this source needs a newer installer", str(ctx.exception))

    def test_cli_keygen_sign_and_check(self):
        env_base = dict(os.environ)
        env_base["PYTHONPATH"] = str(G80CARD_PARENT)

        with tempfile.TemporaryDirectory() as td:
            tdir = Path(td)
            key_dir = tdir / "keys"
            r = subprocess.run(
                [sys.executable, "-m", "g80card", "keygen-test", str(key_dir)],
                capture_output=True,
                text=True,
                env=env_base,
            )
            self.assertEqual(r.returncode, 0, r.stderr)
            seed_file = key_dir / "test.seed.hex"
            pub_file = key_dir / "test.pub"
            self.assertTrue(seed_file.is_file())
            self.assertTrue(pub_file.is_file())
            seed_text = seed_file.read_text(encoding="utf-8")
            pub_text = pub_file.read_text(encoding="utf-8")
            self.assertIn("TEST KEY - never sign a real index", seed_text)
            self.assertIn("TEST KEY - never sign a real index", pub_text)
            seed_hex = [ln.strip() for ln in seed_text.splitlines() if ln.strip() and not ln.startswith("#")][0]

            idx_file = tdir / "index.json"
            idx_file.write_text(json.dumps(_valid_index(), indent=2) + "\n", encoding="utf-8")

            # Check without signature
            r = subprocess.run(
                [sys.executable, "-m", "g80card", "index-check", str(idx_file)],
                capture_output=True,
                text=True,
                env=env_base,
            )
            self.assertEqual(r.returncode, 0, r.stderr)

            # Sign fails when env var is absent
            env_no_seed = dict(env_base)
            env_no_seed.pop("G80_INDEX_SEED", None)
            r = subprocess.run(
                [
                    sys.executable,
                    "-m",
                    "g80card",
                    "index-sign",
                    str(idx_file),
                    "--seed-env",
                    "G80_INDEX_SEED",
                ],
                capture_output=True,
                text=True,
                env=env_no_seed,
            )
            self.assertNotEqual(r.returncode, 0)

            # Sign succeeds when env var is set
            env_with_seed = dict(env_base)
            env_with_seed["G80_INDEX_SEED"] = seed_hex
            r = subprocess.run(
                [
                    sys.executable,
                    "-m",
                    "g80card",
                    "index-sign",
                    str(idx_file),
                    "--seed-env",
                    "G80_INDEX_SEED",
                ],
                capture_output=True,
                text=True,
                env=env_with_seed,
            )
            self.assertEqual(r.returncode, 0, r.stderr)
            sig_file = tdir / "index.json.minisig"
            self.assertTrue(sig_file.is_file())

            # Verify with index-check --sig --pub
            r = subprocess.run(
                [
                    sys.executable,
                    "-m",
                    "g80card",
                    "index-check",
                    str(idx_file),
                    "--sig",
                    str(sig_file),
                    "--pub",
                    str(pub_file),
                ],
                capture_output=True,
                text=True,
                env=env_base,
            )
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("verified", r.stdout)

            # Tamper index.json -> index-check --sig --pub fails
            idx_file.write_bytes(idx_file.read_bytes().replace(b"CarPlay", b"XarPlay", 1))
            r = subprocess.run(
                [
                    sys.executable,
                    "-m",
                    "g80card",
                    "index-check",
                    str(idx_file),
                    "--sig",
                    str(sig_file),
                    "--pub",
                    str(pub_file),
                ],
                capture_output=True,
                text=True,
                env=env_base,
            )
            self.assertNotEqual(r.returncode, 0)

    def test_optional_minisign_cli_verify(self):
        minisign_bin = shutil.which("minisign")
        if not minisign_bin:
            print("note: minisign CLI not installed; skipping minisign -Vm check")
            return
        good_dir = VECTORS_DIR / "good"
        r = subprocess.run(
            [minisign_bin, "-Vm", "index.json", "-p", "key.pub"],
            cwd=str(good_dir),
            capture_output=True,
            text=True,
        )
        self.assertEqual(r.returncode, 0, f"minisign failed: {r.stdout}\n{r.stderr}")


class CommunityTests(unittest.TestCase):
    """community.json, the list of third-party sources (spec 91 section 5)."""

    ROOT = REPO_ROOT / "tests" / "vectors" / "community"

    def _load(self, name):
        d = self.ROOT / name
        return verify_and_parse_community(
            (d / "community.json").read_bytes(),
            (d / "community.json.minisig").read_text(encoding="utf-8"),
            (d / "key.pub").read_text(encoding="utf-8"))

    def test_vectors(self):
        self.assertEqual([s["maintainer"] for s in self._load("good")["sources"]], ["Sam", "Alex"])
        self.assertEqual(self._load("empty")["sources"], [])
        self.assertEqual(len(self._load("unknown_field")["sources"]), 2)
        for name, words in (("bad_sig", "invalid file signature"), ("bad_url", "https://"), ("bad_key", "pubkey"),
                            ("listed_twice", "listed twice"), ("format2", "newer installer")):
            with self.subTest(name), self.assertRaisesRegex(ValueError, words):
                self._load(name)

    def test_vectors_are_what_the_generator_makes(self):
        with tempfile.TemporaryDirectory() as tmp:
            generate_community_vectors(Path(tmp))
            made = {p.relative_to(tmp): p.read_bytes() for p in Path(tmp).rglob("*") if p.is_file()}
        kept = {p.relative_to(self.ROOT): p.read_bytes() for p in self.ROOT.rglob("*") if p.is_file()}
        self.assertEqual(made, kept)

    def test_an_index_is_not_a_list_and_text_rules(self):
        with self.assertRaises(ValueError):
            parse_community(json.dumps(_valid_index()))
        good = json.loads((self.ROOT / "good" / "community.json").read_text(encoding="utf-8"))
        for field, val in (("name", ""), ("name", "x" * 61), ("maintainer", "a\nb"), ("description", None),
                           ("url", "https://a.example/x"), ("url", "https://a.example/?q=/"), ("repo", "file:///x")):
            bad = copy.deepcopy(good)
            bad["sources"][0][field] = val
            with self.subTest(field=field, val=val), self.assertRaises(ValueError):
                parse_community(json.dumps(bad))


if __name__ == "__main__":
    unittest.main(verbosity=2)
