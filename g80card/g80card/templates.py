"""Root files for a card that has none of its own (a blank USB stick, an empty card): T1.3.

The car's UIStateManagerDaemon reads only <version> and <build-date> of the medium's .lge.upgrade.xml
before it enables Update (CheckUpgradeVersion), and nothing reads the .ver before our AppUpgrade runs.
Emulator 2026-12-14: a stick with AppUpgrade + this minimal XML gives "Upgrade Version Compare Result:[3]",
the same as the factory files, with or without a .ver. The .ver written here is a minimal one in the
factory line format (`dir|name|index|crc|size|flag`), so the card looks like every other armed card;
the arm step fills in the CRC and size of our AppUpgrade and .lge.upgrade.xml.

Nothing here is copied from Hyundai's files: the XML holds only the fields UISM reads, and the version is
the SUPPORTED build from the core package's manifest (the arm step then raises it by one, as for any card).
"""
import re
import zipfile
from pathlib import Path
from typing import Tuple, Union

VER_NAME = "2017_G80_9_2_in_touch_USA.ver"
_PKG_DIR = "2017_G80_9_2_in_touch_USA"


class TemplateError(Exception):
    pass


def supported_from_core(core_pkg: Union[str, Path]) -> Tuple[str, str]:
    """(software version, build date) of the first SUPPORTED line of the core package's manifest."""
    text = ""
    with zipfile.ZipFile(str(core_pkg)) as z:
        names = set(z.namelist())
        for a in ("install", "restore", "stock"):        # the frozen builder writes SUPPORTED into each
            n = "payload/installer/manifest.%s" % a
            if n in names:
                text += z.read(n).decode("utf-8", "replace") + "\n"
    for line in text.splitlines():
        p = line.split()
        if len(p) >= 3 and p[0] == "SUPPORTED":
            if not re.match(r"^\d{4}-\d{2}-\d{2}$", p[2]) or not re.search(r"\.\d+$", p[1]):
                raise TemplateError("unusable SUPPORTED line: %r" % line)
            return p[1], p[2]
    raise TemplateError("the core package's manifest has no SUPPORTED line")


def lge_upgrade_xml(version: str, build_date: str) -> bytes:
    lines = [
        '<?xml version="1.0" encoding="utf-8"?>',
        "<dhavn>",
        "\t<upgrade-mode>user</upgrade-mode>",
        "\t<build-date>%s</build-date>" % build_date,
        "\t<version>%s</version>" % version,
        "\t<versionCountry>%s</versionCountry>" % version,
        "</dhavn>",
    ]
    return ("\r\n".join(lines) + "\r\n").encode("utf-8")


def ver_file() -> bytes:
    lines = [
        "+|2|G80APPS.TEMPLATE|GN|%s|2|0" % _PKG_DIR,
        "%s|.lge.upgrade.xml|1|0|0|1" % _PKG_DIR,
        "%s|AppUpgrade|2|0|0|1" % _PKG_DIR,
    ]
    return ("\n".join(lines) + "\n").encode("ascii")


def write_templates(core_pkg: Union[str, Path], out_dir: Union[str, Path]) -> Path:
    """Write .lge.upgrade.xml and the .ver into out_dir (an --update-dir stand-in); returns out_dir."""
    version, build_date = supported_from_core(core_pkg)
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    (out / ".lge.upgrade.xml").write_bytes(lge_upgrade_xml(version, build_date))
    (out / VER_NAME).write_bytes(ver_file())
    return out
