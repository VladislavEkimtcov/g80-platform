#!/usr/bin/env python3
"""Synthetic unit and CLI tests for g80card (spec 90 sections 1-3)."""

import hashlib
import io
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
import zipfile
import zlib
from pathlib import Path
from unittest import mock

G80CARD_PARENT = Path(__file__).resolve().parents[1]
REPO_ROOT = G80CARD_PARENT.parent
if str(G80CARD_PARENT) not in sys.path:
    sys.path.insert(0, str(G80CARD_PARENT))

import g80card.card as card_mod
from g80card import (
    CardError,
    CorePackError,
    PackageError,
    card_state,
    check_package,
    format_state,
    install_card,
    pack_app,
    pack_core,
    read_package,
    sha256_bytes,
    sha256_file,
)


def make_zip(path: Path, entries):
    """Write a zip file from [(arcname, data_bytes, zipinfo_modifier_or_None)]."""
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for item in entries:
            arcname, data = item[0], item[1]
            mod = item[2] if len(item) > 2 else None
            zi = zipfile.ZipInfo(filename=arcname, date_time=(1980, 1, 1, 0, 0, 0))
            zi.create_system = 3
            zi.external_attr = 0o100644 << 16
            if mod is not None:
                mod(zi)
            zf.writestr(zi, data)


def valid_app_meta(app_id="demo", version="1.2.3", payload_files=None):
    if payload_files is None:
        payload_files = {"payload/app.json": b'{"id":"demo"}\n'}
    files = {k: sha256_bytes(v) for k, v in payload_files.items()}
    total = sum(len(v) for v in payload_files.values())
    return {
        "format": 1,
        "id": app_id,
        "name": "Demo App",
        "version": version,
        "type": "app",
        "cars": ["DH.USA.SOP.10.031"],
        "media": ["sd", "usb"],
        "size_kb": (total + 1023) // 1024,
        "min_free_mb": 0,
        "files": files,
    }


def write_synthetic_core_pkg(out_path: Path, shell_v="1.0.2", launcher_v="1.5.0") -> Path:
    """Create a valid synthetic g80.core .g80pkg directly."""
    app_upgrade_bytes = (
        b"#!/bin/bash\n"
        b"# G80 Apps: checked installer / restorer for synthetic test\n"
        b"echo ok\n"
    )
    payload = {
        "payload/AppUpgrade": (app_upgrade_bytes, True),
        "payload/installer/manifest.install": (
            (
                f"ACTION install\nVERSION shell {shell_v}\nVERSION launcher {launcher_v}\n"
                "FILE /app/bin/AppXMData payload/AppXMData " + ("0" * 64) + "\n"
                "SELFTEST /app/bin/AppXMData --selftest\n"
                "TREE /usr_data/g80/launcher tree/launcher launcher.list\n"
            ).encode("utf-8"),
            False,
        ),
        "payload/installer/manifest.restore": (
            (
                "ACTION restore\n"
                "FILE /app/bin/AppXMData payload/AppXMData " + ("0" * 64) + "\n"
                "SELFTEST /app/bin/AppXMData --selftest\n"
            ).encode("utf-8"),
            False,
        ),
        "payload/installer/manifest.stock": (
            b"ACTION stock\nSUPPORTED XX.TST.SOP.10.001 2026-01-01 2.6.37\n",
            False,
        ),
        "payload/installer/payload/AppXMData": (b"FAKE_SHELL_ELF", True),
        "payload/installer/payload/ico_home_180_sxmdata_n.png": (b"PNG_N", False),
        "payload/installer/payload/ico_home_180_sxmdata_f.png": (b"PNG_F", False),
        "payload/installer/payload/ico_home_180_sxmdata_p.png": (b"PNG_P", False),
        "payload/installer/tree/launcher/g80launcher": (b"FAKE_LAUNCHER_ELF", True),
        "payload/installer/tree/launcher/VERSION": (f"{launcher_v}\n".encode("utf-8"), False),
        "payload/installer/tree/launcher/assets/font.ttf": (b"FAKE_FONT", False),
        "payload/installer/launcher.list": (b"00000000 755 g80launcher\n", False),
        "payload/installer/guide/guide.py": (b"# fake guide\n", False),
        "payload/installer/guide/x15_guide.py": (b"# fake\n", False),
        "payload/installer/guide/x15_osd.py": (b"# fake\n", False),
        "payload/installer/guide/x15_ask.py": (b"# fake\n", False),
        "payload/installer/guide/x15_common.py": (b"# fake\n", False),
        "payload/installer/tools/qm_patch.py": (b"# fake qm_patch\n", False),
    }
    files_map = {k: sha256_bytes(v[0]) for k, v in payload.items()}
    total = sum(len(v[0]) for v in payload.values())
    meta = {
        "format": 1,
        "id": "g80.core",
        "name": "G80 Core",
        "version": launcher_v,
        "type": "system",
        "shell": shell_v,
        "launcher": launcher_v,
        "media": ["sd", "usb"],
        "size_kb": (total + 1023) // 1024,
        "min_free_mb": 0,
        "files": files_map,
    }
    entries = [("package.json", (json.dumps(meta, sort_keys=True) + "\n").encode("utf-8"), False)]
    for k, (data, is_exec) in payload.items():
        entries.append((k, data, is_exec))

    from g80card import write_reproducible_zip

    write_reproducible_zip(out_path, entries)
    return out_path


def make_synthetic_app_dir(base: Path, app_id: str, name: str = "Test App", version=1) -> Path:
    d = base / app_id
    (d / "bin").mkdir(parents=True, exist_ok=True)
    (d / "data").mkdir(parents=True, exist_ok=True)
    app_json = {
        "id": app_id,
        "name": name,
        "version": version,
        "exec": f"bin/{app_id}",
        "protocol": "g80app/1",
        "min_free_mb": 8,
    }
    (d / "app.json").write_text(json.dumps(app_json) + "\n", encoding="utf-8")
    exe = d / "bin" / app_id
    exe.write_bytes(b"#!/bin/sh\necho hi\n")
    os.chmod(exe, 0o755)
    (d / "data" / "icon.png").write_bytes(b"\x89PNG\r\n\x1a\nFAKEICON")
    return d


def make_synthetic_card(card_dir: Path, ver_name: str = "XX_TST_10_001.ver") -> dict:
    """Create a synthetic OEM-like card with CRLF .lge.upgrade.xml, .ver, Documents/, and OEM data."""
    card_dir.mkdir(parents=True, exist_ok=True)
    (card_dir / "Data" / "maps").mkdir(parents=True, exist_ok=True)
    (card_dir / "Data" / "maps" / "tile.bin").write_bytes(b"MAP_TILE_BYTES")
    (card_dir / "Documents" / "keep").mkdir(parents=True, exist_ok=True)
    doc_bytes = b"important-user-save-\x00\xff\n"
    (card_dir / "Documents" / "keep" / "save.dat").write_bytes(doc_bytes)

    oem_app_upgrade = b"#!/bin/sh\n# factory updater\necho factory\n"
    (card_dir / "AppUpgrade").write_bytes(oem_app_upgrade)
    os.chmod(card_dir / "AppUpgrade", 0o755)

    oem_xml_bytes = (
        '<?xml version="1.0" encoding="utf-8"?>\r\n'
        "<upgrade>\r\n"
        "  <version>XX.TST.SOP.10.001</version>\r\n"
        "  <versionCountry>XX.TST.SOP.10.001</versionCountry>\r\n"
        "</upgrade>\r\n"
    ).encode("utf-8")
    (card_dir / ".lge.upgrade.xml").write_bytes(oem_xml_bytes)

    ver_lines = [
        "root|.lge.upgrade.xml|1|111|222|0\n",
        "root|AppUpgrade|2|333|444|0\n",
        "Data/maps|tile.bin|3|555|14|0\n",
    ]
    oem_ver_bytes = "".join(ver_lines).encode("utf-8")
    (card_dir / ver_name).write_bytes(oem_ver_bytes)

    return {
        "ver_name": ver_name,
        "AppUpgrade": oem_app_upgrade,
        ".lge.upgrade.xml": oem_xml_bytes,
        ver_name: oem_ver_bytes,
        "doc_bytes": doc_bytes,
    }


def snapshot_tree(root: Path) -> dict:
    snap = {}
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        for fn in sorted(filenames):
            p = Path(dirpath) / fn
            snap[p.relative_to(root).as_posix()] = p.read_bytes()
    return snap


def signed_crc32(data: bytes) -> int:
    c = zlib.crc32(data)
    return c - 0x100000000 if c > 0x7FFFFFFF else c


class TestPackageRules(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="g80test_pkg_"))

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def assert_bad_pkg_rejected_and_card_unchanged(self, bad_pkg: Path, desc: str):
        with self.assertRaises(PackageError, msg=f"expected PackageError for: {desc}"):
            check_package(bad_pkg)
        card = self.tmp / f"card_{desc}"
        make_synthetic_card(card)
        before = snapshot_tree(card)
        with self.assertRaises(CardError, msg=f"expected CardError installing bad pkg: {desc}"):
            install_card(card, app_pkgs=[bad_pkg])
        self.assertEqual(snapshot_tree(card), before, f"card modified by bad package: {desc}")

    def test_valid_package_with_unknown_keys(self):
        payload_data = b'{"id":"demo"}\n'
        meta = valid_app_meta(payload_files={"payload/app.json": payload_data})
        meta["unknown_custom_field"] = {"nested": 42}
        pkg = self.tmp / "good.g80pkg"
        make_zip(
            pkg,
            [
                ("package.json", json.dumps(meta).encode("utf-8")),
                ("payload/app.json", payload_data),
            ],
        )
        parsed = check_package(pkg)
        self.assertEqual(parsed["unknown_custom_field"], {"nested": 42})

    def test_spec90_section1_bad_packages(self):
        payload_data = b'{"id":"demo"}\n'

        # 1. Not a zip
        p = self.tmp / "not_a_zip.g80pkg"
        p.write_bytes(b"this is not a zip file")
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "corrupt_zip")

        # 2. Missing package.json
        p = self.tmp / "no_pkg_json.g80pkg"
        make_zip(p, [("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "missing_package_json")

        # 3. Bad JSON / non-object package.json
        p = self.tmp / "bad_json.g80pkg"
        make_zip(p, [("package.json", b"[1, 2, 3]"), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "non_object_package_json")

        # 4. Bad format != 1
        meta = valid_app_meta()
        meta["format"] = 2
        p = self.tmp / "bad_format.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "bad_format")

        # 5. Bad app id
        meta = valid_app_meta(app_id="Bad-App")
        p = self.tmp / "bad_app_id.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "bad_app_id")

        # 6. Bad system id
        meta = valid_app_meta(app_id="not.core")
        meta["type"] = "system"
        p = self.tmp / "bad_sys_id.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "bad_system_id")

        # 7. Empty name
        meta = valid_app_meta()
        meta["name"] = ""
        p = self.tmp / "bad_name.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "empty_name")

        # 8. Bad semver version
        meta = valid_app_meta(version="1.2")
        p = self.tmp / "bad_ver.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "bad_version")

        # 9. Bad type
        meta = valid_app_meta()
        meta["type"] = "theme"
        p = self.tmp / "bad_type.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "bad_type")

        # 10. Bad requires operator
        meta = valid_app_meta()
        meta["requires"] = {"core": "==1.5.0"}
        p = self.tmp / "bad_requires.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "bad_requires")

        # 11. Bad media
        meta = valid_app_meta()
        meta["media"] = ["cdrom"]
        p = self.tmp / "bad_media.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "bad_media")

        # 12. Bad cars
        meta = valid_app_meta()
        meta["cars"] = [123]
        p = self.tmp / "bad_cars.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "bad_cars")

        # 13. Bad size_kb / min_free_mb
        meta = valid_app_meta()
        meta["size_kb"] = -1
        p = self.tmp / "bad_size.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "bad_size_kb")

        # 14. Non-ASCII entry name
        bad_name = "payload/caf\u00e9.txt"
        meta = valid_app_meta(payload_files={bad_name: payload_data})
        p = self.tmp / "non_ascii.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), (bad_name, payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "non_ascii_name")

        # 15. Backslash in entry name
        bad_name = "payload\\sub.txt"
        meta = valid_app_meta(payload_files={bad_name: payload_data})
        p = self.tmp / "backslash.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), (bad_name, payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "backslash_name")

        # 16. Leading slash
        bad_name = "/payload/app.json"
        meta = valid_app_meta(payload_files={bad_name: payload_data})
        p = self.tmp / "leading_slash.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), (bad_name, payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "leading_slash")

        # 17. '..' component
        bad_name = "payload/../evil"
        meta = valid_app_meta(payload_files={bad_name: payload_data})
        p = self.tmp / "dotdot.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), (bad_name, payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "dotdot_component")

        # 18. Empty component
        bad_name = "payload//app.json"
        meta = valid_app_meta(payload_files={bad_name: payload_data})
        p = self.tmp / "empty_comp.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), (bad_name, payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "empty_component")

        # 19. Starts with ._
        bad_name = "payload/sub/._appledouble"
        meta = valid_app_meta(payload_files={bad_name: payload_data})
        p = self.tmp / "dot_underscore.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), (bad_name, payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "dot_underscore")

        # 20. Card path >= 200 chars ("g80apps/demo/" is 13 chars -> 187 char relpath = 200 total)
        long_rel = "a" * 187
        bad_name = f"payload/{long_rel}"
        meta = valid_app_meta(payload_files={bad_name: payload_data})
        p = self.tmp / "too_long.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), (bad_name, payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "path_over_200")

        # 21. Symlink entry
        meta = valid_app_meta(payload_files={"payload/link": b"/etc/passwd"})
        p = self.tmp / "symlink.g80pkg"
        make_zip(
            p,
            [
                ("package.json", json.dumps(meta).encode()),
                ("payload/link", b"/etc/passwd", lambda zi: setattr(zi, "external_attr", 0o120777 << 16)),
            ],
        )
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "symlink_entry")

        # 22. Directory entry
        meta = valid_app_meta()
        p = self.tmp / "dir_entry.g80pkg"
        make_zip(
            p,
            [
                ("package.json", json.dumps(meta).encode()),
                ("payload/dir/", b"", lambda zi: setattr(zi, "external_attr", 0o040755 << 16)),
                ("payload/app.json", payload_data),
            ],
        )
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "directory_entry")

        # 23. Extra top-level entry outside package.json, icon.png, payload/
        meta = valid_app_meta()
        p = self.tmp / "extra_top.g80pkg"
        make_zip(
            p,
            [
                ("package.json", json.dumps(meta).encode()),
                ("payload/app.json", payload_data),
                ("README.txt", b"stray"),
            ],
        )
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "extra_top_level")

        # 24. Missing payload file listed in files
        meta = valid_app_meta(
            payload_files={"payload/app.json": payload_data, "payload/missing.bin": b"abc"}
        )
        p = self.tmp / "missing_payload.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", payload_data)])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "missing_payload_file")

        # 25. Unlisted payload file present in zip
        meta = valid_app_meta()
        p = self.tmp / "unlisted_payload.g80pkg"
        make_zip(
            p,
            [
                ("package.json", json.dumps(meta).encode()),
                ("payload/app.json", payload_data),
                ("payload/extra.bin", b"extra"),
            ],
        )
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "unlisted_payload_file")

        # 26. SHA-256 mismatch
        meta = valid_app_meta()
        p = self.tmp / "bad_sha.g80pkg"
        make_zip(p, [("package.json", json.dumps(meta).encode()), ("payload/app.json", b"TAMPERED")])
        self.assert_bad_pkg_rejected_and_card_unchanged(p, "sha256_mismatch")

    @unittest.skipIf(os.name == "nt", "packing runs on the Mac/Linux build machine (Unix exec bits, i386 toolchain); Windows only installs")
    def test_pack_app_filter_and_reproducible_zip(self):
        app_dir = make_synthetic_app_dir(self.tmp / "apps", "durak", "Durak", version=2)
        # Files that MUST be excluded by the frozen builder's filter:
        (app_dir / "obj").mkdir()
        (app_dir / "obj" / "main.o").write_bytes(b"OBJ")
        (app_dir / "durak.dSYM" / "Contents").mkdir(parents=True)
        (app_dir / "durak.dSYM" / "Contents" / "Info.plist").write_bytes(b"DSYM")
        (app_dir / "bin" / "helper.o").write_bytes(b"DOT_O")
        (app_dir / ".DS_Store").write_bytes(b"DS")
        (app_dir / "._durak").write_bytes(b"APPLEDOUBLE")
        (app_dir / "save").mkdir()
        (app_dir / "save" / "slot1.txt").write_bytes(b"SAVE")

        pkg1 = self.tmp / "durak1.g80pkg"
        pkg2 = self.tmp / "durak2.g80pkg"
        meta1 = pack_app(app_dir, pkg1)
        meta2 = pack_app(app_dir, pkg2)

        self.assertEqual(pkg1.read_bytes(), pkg2.read_bytes(), "reproducible zip bytes must match")
        self.assertEqual(meta1["version"], "2.0.0")
        self.assertEqual(meta1["min_free_mb"], 8)
        pkg3 = self.tmp / "durak3.g80pkg"
        meta3 = pack_app(app_dir, pkg3, version="1.2.3", requires_core="1.5.0",
                         description="Cards.", maintainer="M", homepage="https://example.org/")
        self.assertEqual(meta3["requires"], {"core": ">=1.5.0"})
        self.assertEqual((meta3["version"], meta3["description"], meta3["maintainer"], meta3["homepage"]),
                         ("1.2.3", "Cards.", "M", "https://example.org/"))
        with self.assertRaises(Exception):
            pack_app(app_dir, self.tmp / "bad.g80pkg", requires_core="1.5")
        self.assertEqual(meta2["id"], "durak")

        with zipfile.ZipFile(pkg1, "r") as zf:
            names = zf.namelist()
            self.assertEqual(names, sorted(names))
            self.assertIn("icon.png", names)
            self.assertIn("package.json", names)
            self.assertIn("payload/app.json", names)
            self.assertIn("payload/bin/durak", names)
            self.assertIn("payload/data/icon.png", names)
            for excluded in ("obj", "dSYM", ".o", "DS_Store", "._durak", "save"):
                self.assertFalse(any(excluded in n for n in names), f"unexpected {excluded} in {names}")
            exe_info = zf.getinfo("payload/bin/durak")
            json_info = zf.getinfo("payload/app.json")
            self.assertEqual(exe_info.date_time, (1980, 1, 1, 0, 0, 0))
            self.assertEqual(exe_info.external_attr >> 16, 0o100755)
            self.assertEqual(json_info.external_attr >> 16, 0o100644)

        # --version override
        pkg3 = self.tmp / "durak3.g80pkg"
        meta3 = pack_app(app_dir, pkg3, version="3.4.5", media="sd", cars="DH.USA.SOP.10.031")
        self.assertEqual(meta3["version"], "3.4.5")
        self.assertEqual(meta3["media"], ["sd"])
        self.assertEqual(meta3["cars"], ["DH.USA.SOP.10.031"])


class TestCoreAndCardInstall(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="g80test_card_"))
        self.core_pkg = write_synthetic_core_pkg(self.tmp / "g80.core-1.5.0.g80pkg")
        self.app1_dir = make_synthetic_app_dir(self.tmp / "src", "durak", "Durak", version=1)
        self.app2_dir = make_synthetic_app_dir(self.tmp / "src", "q20", "Twenty Questions", version=2)
        self.app1_pkg = self.tmp / "durak-1.0.0.g80pkg"
        self.app2_pkg = self.tmp / "q20-2.0.0.g80pkg"
        pack_app(self.app1_dir, self.app1_pkg)
        pack_app(self.app2_dir, self.app2_pkg)

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_ver_patch_keeps_line_endings(self):
        """The root .ver keeps its own line endings on every OS (the OEM file is LF; Windows text mode
        would have rewritten all of it as CRLF)."""
        from g80card.card import compute_ver_crc_size, patch_ver_file
        repl = self.tmp / "AppUpgrade"
        repl.write_bytes(b"#!/bin/bash\necho new\n")
        size, _u, signed = compute_ver_crc_size(repl)
        for nl in (b"\n", b"\r\n"):
            ver = self.tmp / "x.ver"
            ver.write_bytes(b"+|24468|DH17MY.USA.SOP.xx.031|GN" + nl
                            + b"CAR|.lge.upgrade.xml|331927|1549025990|2670|1" + nl
                            + b"CAR|AppUpgrade|331929|1357854614|8782|1" + nl)
            patch_ver_file(ver, "AppUpgrade", repl)
            want = (b"+|24468|DH17MY.USA.SOP.xx.031|GN" + nl
                    + b"CAR|.lge.upgrade.xml|331927|1549025990|2670|1" + nl
                    + b"CAR|AppUpgrade|331929|" + str(signed).encode() + b"|" + str(size).encode() + b"|1" + nl)
            self.assertEqual(ver.read_bytes(), want)

    def _assert_no_appledouble(self, root: Path):
        for p in root.rglob("*"):
            self.assertFalse(p.name.startswith("._"), f"found ._ file: {p}")

    def test_first_arm_install_restore_stock(self):
        # --- ACTION: install ---
        card_inst = self.tmp / "card_install"
        orig = make_synthetic_card(card_inst)
        install_card(card_inst, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg, self.app2_pkg])
        self._assert_no_appledouble(card_inst)

        inst_dir = card_inst / "g80apps" / ".installer"
        self.assertTrue((inst_dir / "manifest").is_file())
        self.assertIn("ACTION install", (inst_dir / "manifest").read_text())
        self.assertTrue((inst_dir / "payload" / "AppXMData").is_file())
        self.assertTrue((inst_dir / "tree" / "launcher" / "g80launcher").is_file())
        self.assertTrue((inst_dir / "launcher.list").is_file())
        self.assertTrue((inst_dir / "guide" / "guide.py").is_file())
        self.assertTrue((inst_dir / "tools" / "qm_patch.py").is_file())

        # Apps installed and executable bits preserved
        self.assertTrue(os.access(card_inst / "g80apps" / "durak" / "bin" / "durak", os.X_OK))
        self.assertTrue(os.access(card_inst / "g80apps" / "q20" / "bin" / "q20", os.X_OK))

        # Stash matches originals
        for fname in ("AppUpgrade", ".lge.upgrade.xml", orig["ver_name"]):
            self.assertEqual((inst_dir / "stash" / fname).read_bytes(), orig[fname])

        # Root XML bumped by 1 with CRLF preserved
        xml_bytes = (card_inst / ".lge.upgrade.xml").read_bytes()
        self.assertIn(b"\r\n", xml_bytes)
        self.assertNotIn(b"\r\n", xml_bytes.replace(b"\r\n", b""))
        xml_text = xml_bytes.decode("utf-8")
        self.assertIn("<version>XX.TST.SOP.10.002</version>", xml_text)
        self.assertIn("<versionCountry>XX.TST.SOP.10.002</versionCountry>", xml_text)

        # Root .ver CRC and size match new AppUpgrade and .lge.upgrade.xml
        ver_lines = (card_inst / orig["ver_name"]).read_text().splitlines()
        au_bytes = (card_inst / "AppUpgrade").read_bytes()
        au_crc, au_size = signed_crc32(au_bytes), len(au_bytes)
        xml_crc, xml_size = signed_crc32(xml_bytes), len(xml_bytes)
        self.assertIn(f"root|.lge.upgrade.xml|1|{xml_crc}|{xml_size}|0", ver_lines)
        self.assertIn(f"root|AppUpgrade|2|{au_crc}|{au_size}|0", ver_lines)
        self.assertIn("Data/maps|tile.bin|3|555|14|0", ver_lines)

        # STATE format and line order
        state_lines = (inst_dir / "STATE").read_text().splitlines()
        self.assertEqual(state_lines[0], "state armed")
        self.assertEqual(state_lines[1], "action install")
        self.assertRegex(
            state_lines[2],
            r"^armed \d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2} shell 1\.0\.2 launcher 1\.5\.0$",
        )
        self.assertEqual(
            state_lines[3:6],
            [
                f"stash AppUpgrade {sha256_bytes(orig['AppUpgrade'])}",
                f"stash .lge.upgrade.xml {sha256_bytes(orig['.lge.upgrade.xml'])}",
                f"stash {orig['ver_name']} {sha256_bytes(orig[orig['ver_name']])}",
            ],
        )
        self.assertEqual(
            state_lines[6:9],
            [
                f"root AppUpgrade {sha256_bytes(au_bytes)}",
                f"root .lge.upgrade.xml {sha256_bytes(xml_bytes)}",
                f"root {orig['ver_name']} {sha256_file(card_inst / orig['ver_name'])}",
            ],
        )

        # Documents/ and OEM files untouched
        self.assertEqual((card_inst / "Documents" / "keep" / "save.dat").read_bytes(), orig["doc_bytes"])
        self.assertEqual((card_inst / "Data" / "maps" / "tile.bin").read_bytes(), b"MAP_TILE_BYTES")
        self.assertFalse((card_inst / "g80cp_off").exists())

        # --- ACTION: restore ---
        card_rest = self.tmp / "card_restore"
        make_synthetic_card(card_rest)
        install_card(card_rest, core_pkg=self.core_pkg, arm="restore", app_pkgs=[self.app1_pkg])
        rest_inst = card_rest / "g80apps" / ".installer"
        self.assertIn("ACTION restore", (rest_inst / "manifest").read_text())
        self.assertTrue((rest_inst / "payload").is_dir())
        self.assertFalse((rest_inst / "tree").exists())
        self.assertFalse((rest_inst / "launcher.list").exists())
        self.assertTrue((rest_inst / "guide").is_dir())
        self.assertTrue((rest_inst / "tools").is_dir())

        # --- ACTION: stock ---
        card_stock = self.tmp / "card_stock"
        make_synthetic_card(card_stock)
        install_card(card_stock, core_pkg=self.core_pkg, arm="stock", app_pkgs=[])
        stock_inst = card_stock / "g80apps" / ".installer"
        self.assertIn("ACTION stock", (stock_inst / "manifest").read_text())
        self.assertFalse((stock_inst / "payload").exists())
        self.assertFalse((stock_inst / "tree").exists())
        self.assertFalse((stock_inst / "launcher.list").exists())
        self.assertTrue((stock_inst / "guide").is_dir())
        self.assertTrue((stock_inst / "tools").is_dir())
        self.assertTrue((card_stock / "g80cp_off").is_file())

    def test_rearm_half_disarm_plain_rebuild_and_stock_then_install(self):
        card = self.tmp / "card_lifecycle"
        orig = make_synthetic_card(card)
        install_card(card, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
        inst_dir = card / "g80apps" / ".installer"
        stash_hashes = {
            f: sha256_file(inst_dir / "stash" / f)
            for f in ("AppUpgrade", ".lge.upgrade.xml", orig["ver_name"])
        }

        # Re-arm keeps stash
        install_card(card, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
        for f, h in stash_hashes.items():
            self.assertEqual(sha256_file(inst_dir / "stash" / f), h)

        # Plain rebuild (no --arm) replaces apps as a whole and keeps .installer payload + STATE + Documents
        (card / "g80apps" / "durak" / "stale.txt").write_text("stale")
        install_card(card, app_pkgs=[self.app2_pkg])
        self.assertFalse((card / "g80apps" / "durak").exists())
        self.assertTrue((card / "g80apps" / "q20" / "bin" / "q20").is_file())
        self.assertTrue((inst_dir / "manifest").is_file())
        self.assertTrue((inst_dir / "payload" / "AppXMData").is_file())
        self.assertTrue((inst_dir / "tree" / "launcher" / "g80launcher").is_file())
        self.assertEqual((card / "Documents" / "keep" / "save.dat").read_bytes(), orig["doc_bytes"])

        # Half-disarmed: move stashed .lge.upgrade.xml back to root and set STATE disarming
        shutil.move(str(inst_dir / "stash" / ".lge.upgrade.xml"), str(card / ".lge.upgrade.xml"))
        state_txt = (inst_dir / "STATE").read_text().replace("state armed\n", "state disarming\n", 1)
        (inst_dir / "STATE").write_text(state_txt)

        # Plain rebuild warns and leaves disarming
        install_card(card, app_pkgs=[self.app1_pkg])
        self.assertTrue((card / ".lge.upgrade.xml").read_bytes() == orig[".lge.upgrade.xml"])
        self.assertFalse((inst_dir / "stash" / ".lge.upgrade.xml").exists())

        # Half-disarmed re-arm moves root file back into stash and re-arms
        install_card(card, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
        self.assertEqual((inst_dir / "stash" / ".lge.upgrade.xml").read_bytes(), orig[".lge.upgrade.xml"])
        self.assertIn("<version>XX.TST.SOP.10.002</version>", (card / ".lge.upgrade.xml").read_text())
        self.assertEqual(card_state(card)["state"], "armed")

        # stock writes g80cp_off; plain rebuild keeps it; install removes it
        install_card(card, core_pkg=self.core_pkg, arm="stock", app_pkgs=[self.app1_pkg])
        self.assertTrue((card / "g80cp_off").is_file())
        install_card(card, app_pkgs=[self.app1_pkg])
        self.assertTrue((card / "g80cp_off").is_file())
        install_card(card, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
        self.assertFalse((card / "g80cp_off").exists())

    def test_blank_card_gets_template_root_files(self):
        import zlib
        from g80card.templates import supported_from_core
        blank = self.tmp / "blank_stick"
        blank.mkdir()
        saved = os.environ.pop("G80_UPDATE_DIR", None)
        try:
            install_card(blank, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
            version, date = supported_from_core(self.core_pkg)
            xml = (blank / ".lge.upgrade.xml").read_bytes()
            head, last = version.rsplit(".", 1)
            bumped = "%s.%0*d" % (head, len(last), int(last) + 1)
            self.assertIn(("<version>%s</version>" % bumped).encode(), xml)
            self.assertIn(("<versionCountry>%s</versionCountry>" % bumped).encode(), xml)
            self.assertIn(("<build-date>%s</build-date>" % date).encode(), xml)
            self.assertIn(b"\r\n", xml)
            ver = (blank / "2017_G80_9_2_in_touch_USA.ver").read_text()
            au = (blank / "AppUpgrade").read_bytes()
            crc = zlib.crc32(au)
            crc = crc - 0x100000000 if crc > 0x7FFFFFFF else crc
            self.assertIn("|AppUpgrade|2|%d|%d|1" % (crc, len(au)), ver)
            state = (blank / "g80apps" / ".installer" / "STATE").read_text()
            self.assertNotIn("\nstash ", state)
            # re-arm of a card with no stash lines works (the frozen script aborts here)
            install_card(blank, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
            self.assertIn("state armed", (blank / "g80apps" / ".installer" / "STATE").read_text())
            self.assertEqual([p.name for p in blank.glob("*.ver")], ["2017_G80_9_2_in_touch_USA.ver"])
        finally:
            if saved is not None:
                os.environ["G80_UPDATE_DIR"] = saved

    def test_card_with_nothing_to_stash_uses_update_dir(self):
        usb = self.tmp / "usb_card"
        usb.mkdir()
        upd = self.tmp / "update_dir"
        upd.mkdir()
        (upd / ".lge.upgrade.xml").write_bytes(
            b"<upgrade>\r\n<version>XX.TST.SOP.10.010</version>\r\n</upgrade>\r\n"
        )
        (upd / "2017_G80_9_2_in_touch_USA.ver").write_text(
            "root|AppUpgrade|1|0|0|0\nroot|.lge.upgrade.xml|2|0|0|0\n"
        )

        st = install_card(usb, core_pkg=self.core_pkg, arm="restore", update_dir=upd, app_pkgs=[self.app1_pkg])
        self.assertEqual(st["state"], "armed")
        self.assertEqual(st["action"], "restore")
        self.assertEqual(st["stash"], [])
        self.assertTrue((usb / "Documents").is_dir())
        self.assertTrue((usb / "2017_G80_9_2_in_touch_USA.ver").is_file())
        self.assertIn("<version>XX.TST.SOP.10.011</version>", (usb / ".lge.upgrade.xml").read_text())

    def _update_dir(self, name, *vers):
        upd = self.tmp / name
        upd.mkdir()
        (upd / ".lge.upgrade.xml").write_bytes(b"<upgrade>\r\n<version>XX.TST.SOP.10.010</version>\r\n</upgrade>\r\n")
        for v in vers:
            (upd / v).write_text("%s|AppUpgrade|1|0|0|0\n%s|.lge.upgrade.xml|2|0|0|0\n" % (v[:-4], v[:-4]))
        return upd

    def test_update_dir_of_another_car(self):
        """The .ver is named after the car's package: the update folder says which, not a name in our code."""
        name = "2016_Genesis_9_2_in_touch_USA.ver"
        upd = self._update_dir("update_2016", name)
        usb = self.tmp / "usb_2016"
        usb.mkdir()
        install_card(usb, core_pkg=self.core_pkg, arm="install", update_dir=upd, app_pkgs=[self.app1_pkg])
        self.assertEqual([p.name for p in usb.glob("*.ver")], [name])
        state = (usb / "g80apps" / ".installer" / "STATE").read_text()
        self.assertIn("root %s " % name, state)
        self.assertIn("|AppUpgrade|1|", (usb / name).read_text())
        self.assertNotIn("|AppUpgrade|1|0|0|", (usb / name).read_text())      # CRC and size of ours filled in

        # armed again from another folder: still one .ver, or the arm after that would refuse the card
        for upd2 in (self._update_dir("update_2017", "2017_G80_9_2_in_touch_USA.ver"), upd):
            install_card(usb, core_pkg=self.core_pkg, arm="install", update_dir=upd2, app_pkgs=[self.app1_pkg])
            self.assertEqual([p.name for p in usb.glob("*.ver")], [name])

    def test_own_ver_of_another_car_is_kept(self):
        """A 2016 card has its own .ver: stashed under its own name, the update folder is not asked."""
        name = "2016_Genesis_9_2_in_touch_USA.ver"
        src = self._update_dir("card_2016", name)
        (src / "AppUpgrade").write_bytes(b"factory updater")
        own = (src / name).read_bytes()
        install_card(src, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
        self.assertEqual((src / "g80apps" / ".installer" / "stash" / name).read_bytes(), own)
        self.assertEqual([p.name for p in src.glob("*.ver")], [name])

    def test_update_dir_without_one_clear_ver(self):
        for i, (vers, why) in enumerate((((), "no .ver file"), (("a.ver", "b.ver"), "more than one .ver"))):
            upd = self._update_dir("update_bad%d" % i, *vers)
            usb = self.tmp / ("usb_bad%d" % i)
            usb.mkdir()
            with self.assertRaisesRegex(CardError, why):
                install_card(usb, core_pkg=self.core_pkg, arm="install", update_dir=upd, app_pkgs=[self.app1_pkg])
            self.assertEqual(snapshot_tree(usb), {})      # nothing written

    def test_refusals(self):
        # 1. Magic card (AppUpgrade.oem)
        c1 = self.tmp / "magic1"
        make_synthetic_card(c1)
        (c1 / "AppUpgrade.oem").write_bytes(b"oem")
        before = snapshot_tree(c1)
        with self.assertRaises(CardError):
            install_card(c1, core_pkg=self.core_pkg, arm="install")
        self.assertEqual(snapshot_tree(c1), before)

        # 2. Magic card (g80mod/oem_stock)
        c2 = self.tmp / "magic2"
        make_synthetic_card(c2)
        (c2 / "g80mod").mkdir()
        (c2 / "g80mod" / "oem_stock").write_bytes(b"oem")
        before = snapshot_tree(c2)
        with self.assertRaises(CardError):
            install_card(c2, app_pkgs=[self.app1_pkg])
        self.assertEqual(snapshot_tree(c2), before)

        # 3. Our AppUpgrade at root with no STATE
        c3 = self.tmp / "ours_no_state"
        make_synthetic_card(c3)
        (c3 / "AppUpgrade").write_bytes(b"#!/bin/bash\n# G80 Apps: checked installer\n")
        before = snapshot_tree(c3)
        with self.assertRaises(CardError):
            install_card(c3, core_pkg=self.core_pkg, arm="install")
        self.assertEqual(snapshot_tree(c3), before)

        # 4. Two .ver files at root
        c4 = self.tmp / "two_vers"
        make_synthetic_card(c4)
        (c4 / "second.ver").write_text("root|AppUpgrade|1|0|0|0\n")
        before = snapshot_tree(c4)
        with self.assertRaises(CardError):
            install_card(c4, core_pkg=self.core_pkg, arm="install")
        self.assertEqual(snapshot_tree(c4), before)

        # 5. --arm without --core
        c5 = self.tmp / "no_core"
        make_synthetic_card(c5)
        with self.assertRaises(CardError):
            install_card(c5, arm="install")

    # ------------------------------------------------------------------ copy first (spec 90 section 3.4)
    def test_copy_first_write_and_move(self):
        from unittest import mock
        from g80card import card as c
        d = self.tmp / "cf"
        d.mkdir()
        t = d / "f.bin"
        t.write_bytes(b"old")
        (d / (c.TEMP_PREFIX + "f.bin")).write_bytes(b"left by a power cut")
        c._write_file_plain(t, b"new", mode=0o755)
        self.assertEqual(t.read_bytes(), b"new")
        self.assertEqual(sorted(os.listdir(d)), ["f.bin"])          # the stale temp file is gone too
        if os.name == "posix":                                    # Windows keeps no executable bit
            self.assertTrue(os.stat(t).st_mode & 0o100)

        # a copy that reads back different never replaces the target, and leaves no temp file
        real = c._read_or_none
        with mock.patch.object(c, "_read_or_none", lambda q: b"rot" if q.name.startswith(c.TEMP_PREFIX) else real(q)):
            with self.assertRaises(c.ReadBackError):
                c._write_file_plain(t, b"newer")
        self.assertEqual(t.read_bytes(), b"new")
        self.assertEqual(sorted(os.listdir(d)), ["f.bin"])

        # a move deletes the original only after the copy reads back the same
        dst = d / "sub" / "g.bin"
        with mock.patch.object(c, "_read_or_none", lambda q: b"rot" if q.name.startswith(c.TEMP_PREFIX) else real(q)):
            with self.assertRaises(c.ReadBackError):
                c._move_verified(t, dst)
        self.assertEqual(t.read_bytes(), b"new")
        self.assertFalse(dst.exists())
        c._move_verified(t, dst)
        self.assertFalse(t.exists())
        self.assertEqual(dst.read_bytes(), b"new")

    def test_copy_first_cut_swap_is_put_back(self):
        """A run cut off between the two renames of the g80apps/ swap leaves only g80apps.old (and maybe a whole
        g80apps.new): the next run puts g80apps.old back, so the STATE and the stash of the card's own files
        survive. The frozen builder deleted g80apps.old at the start: the card's own files were lost."""
        card = self.tmp / "cut_swap"
        orig = make_synthetic_card(card)
        install_card(card, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
        stash = card / "g80apps" / ".installer" / "stash"
        want = {f: sha256_file(stash / f) for f in os.listdir(stash)}
        os.replace(card / "g80apps", card / "g80apps.old")
        (card / "g80apps.new" / "half").mkdir(parents=True)
        info = install_card(card, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app2_pkg])
        self.assertEqual(info["state"], "armed")
        self.assertFalse((card / "g80apps.old").exists())
        self.assertFalse((card / "g80apps.new").exists())
        self.assertEqual({f: sha256_file(stash / f) for f in os.listdir(stash)}, want)
        self.assertEqual(want[".lge.upgrade.xml"], hashlib.sha256(orig[".lge.upgrade.xml"]).hexdigest())
        self.assertTrue((card / "g80apps" / "q20" / "bin" / "q20").is_file())

        # the swap finished but the old folder was not deleted yet: g80apps/ is the newer one, .old goes
        shutil.copytree(card / "g80apps", card / "g80apps.old")
        (card / "g80apps.old" / "marker").write_text("older")
        install_card(card, app_pkgs=[self.app2_pkg])
        self.assertFalse((card / "g80apps.old").exists())
        self.assertEqual(card_state(card)["state"], "armed")

    def test_copy_first_lone_old_stash_is_refused(self):
        """A first arm deletes an old stash only when every file in it is back at the card root, byte for byte."""
        card = self.tmp / "lone_stash"
        make_synthetic_card(card)
        install_card(card, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
        inst = card / "g80apps" / ".installer"
        stash = inst / "stash"
        # the car's disarm: the card's own files back at the root (copies; the stash keeps its own)
        for f in os.listdir(stash):
            shutil.copyfile(stash / f, card / f)
        state = inst / "STATE"
        state.write_text(state.read_text().replace("state armed\n", "state disarmed\n", 1))
        (card / ".lge.upgrade.xml").write_bytes(b"<not the card's own/>")
        before = snapshot_tree(card)
        with self.assertRaises(CardError) as cm:
            install_card(card, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
        self.assertIn("stash/.lge.upgrade.xml", str(cm.exception))
        self.assertEqual(snapshot_tree(card), before)
        # with the card's own file back, the same arm goes ahead
        shutil.copyfile(stash / ".lge.upgrade.xml", card / ".lge.upgrade.xml")
        self.assertEqual(install_card(card, core_pkg=self.core_pkg, arm="install",
                                      app_pkgs=[self.app1_pkg])["state"], "armed")

    def test_copy_first_swap_that_reads_back_wrong_is_undone(self):
        from unittest import mock
        from g80card import card as c
        card = self.tmp / "bad_swap"
        make_synthetic_card(card)
        install_card(card, core_pkg=self.core_pkg, arm="install", app_pkgs=[self.app1_pkg])
        before = snapshot_tree(card / "g80apps")
        real = c._tree_hashes
        calls = []

        def rotten(top):
            out = real(top)
            calls.append(top.name)
            if top.name == "g80apps":
                out = dict(out)
                out[sorted(out)[0]] = "0" * 64
            return out

        with mock.patch.object(c, "_tree_hashes", rotten):
            with self.assertRaises(c.ReadBackError) as cm:
                install_card(card, app_pkgs=[self.app2_pkg])
        self.assertIn("the earlier g80apps/ is back", str(cm.exception))
        self.assertEqual(calls, ["g80apps.new", "g80apps"])
        self.assertEqual(snapshot_tree(card / "g80apps"), before)
        self.assertFalse((card / "g80apps.old").exists())
        self.assertEqual(card_state(card)["state"], "armed")

    def test_flush_is_the_cards_volume_only(self):
        """os.sync() waits for every mounted drive, a sleeping network drive included; it is only the fallback."""
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d, True)
        (Path(d) / "f").write_bytes(b"x" * 100000)
        with mock.patch.object(card_mod.os, "sync", create=True) as whole:
            if sys.platform == "darwin":
                self.assertTrue(card_mod._sync_volume_native(Path(d)))
                card_mod.sync_volume(d)
                whole.assert_not_called()
            with mock.patch.object(card_mod, "_sync_volume_native", return_value=False):
                card_mod.sync_volume(d)
                self.assertEqual(whole.call_count, 1, "no per-volume call: the whole system is flushed")
                card_mod.sync_volume(Path(d) / "pulled")
                self.assertEqual(whole.call_count, 1, "a card that is gone: nothing to flush")

    def test_state_format_and_cli_roundtrip(self):
        card = self.tmp / "cli_card"
        orig = make_synthetic_card(card)
        app_dir = make_synthetic_app_dir(self.tmp / "cli_apps", "alpha", "Alpha", version=1)
        pkg_out = self.tmp / "alpha-1.0.0.g80pkg"

        env = dict(os.environ)
        env["PYTHONPATH"] = str(G80CARD_PARENT)

        r1 = subprocess.run(
            [sys.executable, "-m", "g80card", "pack-app", str(app_dir), str(pkg_out)],
            cwd=str(G80CARD_PARENT),
            env=env,
            capture_output=True,
            text=True,
        )
        self.assertEqual(r1.returncode, 0, r1.stderr)

        r2 = subprocess.run(
            [sys.executable, "-m", "g80card", "check", str(pkg_out)],
            cwd=str(G80CARD_PARENT),
            env=env,
            capture_output=True,
            text=True,
        )
        self.assertEqual(r2.returncode, 0, r2.stderr)

        r3 = subprocess.run(
            [
                sys.executable,
                "-m",
                "g80card",
                "install",
                str(card),
                "--core",
                str(self.core_pkg),
                "--arm",
                "install",
                str(pkg_out),
            ],
            cwd=str(G80CARD_PARENT),
            env=env,
            capture_output=True,
            text=True,
        )
        self.assertEqual(r3.returncode, 0, r3.stderr)

        r4 = subprocess.run(
            [sys.executable, "-m", "g80card", "state", str(card)],
            cwd=str(G80CARD_PARENT),
            env=env,
            capture_output=True,
            text=True,
        )
        self.assertEqual(r4.returncode, 0, r4.stderr)
        lines = dict(ln.split(" ", 1) for ln in r4.stdout.strip().splitlines())
        self.assertEqual(lines["state"], "armed")
        self.assertEqual(lines["action"], "install")
        self.assertEqual(lines["apps"], "alpha")
        self.assertEqual(
            lines["stash"],
            ",".join(sorted(["AppUpgrade", ".lge.upgrade.xml", orig["ver_name"]])),
        )
        self.assertEqual(
            lines["root"],
            ",".join(sorted(["AppUpgrade", ".lge.upgrade.xml", orig["ver_name"]])),
        )
        self.assertEqual(lines["g80cp_off"], "no")

    @unittest.skipIf(os.name == "nt", "packing runs on the Mac/Linux build machine (Unix exec bits, i386 toolchain); Windows only installs")
    def test_pack_core_synthetic_platform_tree(self):
        """Exercise pack-core end-to-end on a synthetic platform tree (no real build/ or firmware)."""
        plat = self.tmp / "fake_platform"
        for rel in (
            "build/shell",
            "build/launcher/assets",
            "build/sound",
            "core/settings",
            "core/shell",
            "core/install",
            "sdk/python/g80guide",
            "tools",
        ):
            (plat / rel).mkdir(parents=True, exist_ok=True)

        (plat / "build" / "shell" / "AppXMData").write_bytes(b"FAKE_SHELL")
        (plat / "build" / "launcher" / "g80launcher").write_bytes(b"FAKE_LAUNCHER")
        (plat / "build" / "sound" / "g80-sound").write_bytes(b"FAKE_SOUND")
        (plat / "core" / "settings" / "SurroundPane.qml").write_text("import QtQuick 1.1\n")
        (plat / "build" / "launcher" / "VERSION").write_text("1.5.0\n", encoding="utf-8")
        (plat / "build" / "launcher" / "assets" / "bg.bin").write_bytes(b"BG")
        (plat / "core" / "shell" / "shell_core.h").write_text('#define SHELL_VERSION "1.0.2"\n')
        (plat / "core" / "install" / "AppUpgrade").write_bytes(b"#!/bin/bash\n# G80 Apps: checked installer\necho ok\n")
        (plat / "core" / "install" / "known_versions.txt").write_text(
            "SUPPORTED XX.TST.SOP.10.001 2026-01-01 2.6.37\n"
            "FACTORY /app/bin/AppXMData " + ("a" * 64) + " XX.TST.SOP.10.001\n"
            "PATCHED /app/share/AppHomeMenu/localization/DHAVN_AppHomeScreen_en.qm " + ("b" * 64) + " XX.TST.SOP.10.001 STR_HOME_XMDATA Apps\n"
            "PATCHED /app/share/AppHomeMenu/localization/DHAVN_AppHomeScreen_es-na.qm " + ("c" * 64) + " XX.TST.SOP.10.001 STR_HOME_XMDATA Apps\n"
            "PATCHED /app/share/AppHomeMenu/localization/DHAVN_AppHomeScreen_fr-na.qm " + ("d" * 64) + " XX.TST.SOP.10.001 STR_HOME_XMDATA Apps\n"
        )
        (plat / "core" / "install" / "guide.py").write_text("print('guide')\n")
        for gname in ("x15_guide.py", "x15_osd.py", "x15_ask.py", "x15_common.py"):
            (plat / "sdk" / "python" / "g80guide" / gname).write_text("print('ok')\n")
        shutil.copyfile(REPO_ROOT / "sdk" / "python" / "g80guide" / "py26_lint.py", plat / "sdk" / "python" / "g80guide" / "py26_lint.py")
        shutil.copyfile(REPO_ROOT / "tools" / "cardgen.py", plat / "tools" / "cardgen.py")
        (plat / "tools" / "qm_patch.py").write_text("print('qmp')\n")
        (plat / "tools" / "make_icon.py").write_text(
            "import os, sys\n"
            "d = sys.argv[1]\n"
            "for s in 'nfp':\n"
            "    open(os.path.join(d, f'ico_home_180_sxmdata_{s}.png'), 'wb').write(b'PNG_' + s.encode())\n"
        )
        (plat / "tools" / "toolchain.sh").write_text("shell_needed_check() { echo 'shell NEEDED ok'; return 0; }\n")

        # Fake `file` binary on PATH reporting i386 ELF
        fake_bin = self.tmp / "fake_bin"
        fake_bin.mkdir()
        fake_file = fake_bin / "file"
        fake_file.write_text("#!/bin/sh\necho \"$1: ELF 32-bit LSB executable, Intel 80386\"\n")
        os.chmod(fake_file, 0o755)

        out_core = self.tmp / "built_core.g80pkg"
        old_path = os.environ.get("PATH", "")
        old_fw = os.environ.get("G80_FW_DIR")
        try:
            os.environ["PATH"] = f"{fake_bin}:{old_path}"
            os.environ["G80_FW_DIR"] = str(self.tmp / "no_such_fw")
            meta = pack_core(plat, out_core)
        finally:
            os.environ["PATH"] = old_path
            if old_fw is None:
                os.environ.pop("G80_FW_DIR", None)
            else:
                os.environ["G80_FW_DIR"] = old_fw

        self.assertEqual(meta["id"], "g80.core")
        self.assertEqual(meta["version"], "1.5.0")
        self.assertEqual(meta["shell"], "1.0.2")
        self.assertEqual(meta["launcher"], "1.5.0")
        with zipfile.ZipFile(out_core, "r") as zf:
            names = set(zf.namelist())
            for req in (
                "payload/AppUpgrade",
                "payload/installer/manifest.install",
                "payload/installer/manifest.restore",
                "payload/installer/manifest.stock",
                "payload/installer/payload/AppXMData",
                "payload/installer/payload/ico_home_180_sxmdata_n.png",
                "payload/installer/tree/launcher/g80launcher",
                "payload/installer/tree/launcher/VERSION",
                "payload/installer/tree/launcher/g80-sound",
                "payload/installer/payload/SurroundPane.qml",
                "payload/installer/tree/launcher/assets/bg.bin",
                "payload/installer/launcher.list",
                "payload/installer/guide/guide.py",
                "payload/installer/tools/qm_patch.py",
            ):
                self.assertIn(req, names)
            m_inst = zf.read("payload/installer/manifest.install").decode("utf-8")
            m_rest = zf.read("payload/installer/manifest.restore").decode("utf-8")
            m_stock = zf.read("payload/installer/manifest.stock").decode("utf-8")
            self.assertIn("VERSION shell 1.0.2", m_inst)
            self.assertIn("VERSION launcher 1.5.0", m_inst)
            self.assertIn("SELFTEST /app/bin/AppXMData --selftest", m_inst)
            self.assertIn("TREE /usr_data/g80/launcher tree/launcher launcher.list", m_inst)
            self.assertNotIn("VERSION ", m_rest)
            self.assertIn("FILE /app/bin/AppXMData payload/AppXMData", m_rest)
            for m in (m_inst, m_rest):
                self.assertIn("FILE /app/share/AppSettings/qml/DHAVN_AppSettings_Sound_Surround.qml payload/SurroundPane.qml", m)
            self.assertNotIn("FILE ", m_stock)
            self.assertIn("ACTION stock", m_stock)


if __name__ == "__main__":
    unittest.main(verbosity=2)
