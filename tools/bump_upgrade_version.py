#!/usr/bin/env python3
"""Raise the version in a staged .lge.upgrade.xml by one.

    bump_upgrade_version.py <.lge.upgrade.xml>

The head unit (UIStateManagerDaemon, CheckUpgradeVersion) compares <version> and
<build-date> of the medium with the installed software. The Update button is only
enabled when the medium is the same or newer; "newer" also raises the factory
"update found" popup on insert. A probe card built from the downloaded package would
only be "the same" as a car that already runs that package, and "older" than a car
running anything later, so the builders stamp it as downloaded version + 1
(DH.USA.SOP.10.031 -> DH.USA.SOP.10.032). Details: docs/06 section 2.
"""
import re
import sys


def bump(version: str) -> str:
    head, last = version.rsplit(".", 1)
    return "%s.%0*d" % (head, len(last), int(last) + 1)


def main(path: str) -> int:
    text = open(path, encoding="utf-8", newline="").read()   # keep the CRLF line ends
    m = re.search(r"<version>([^<]+)</version>", text)
    if not m or not re.search(r"\.\d+$", m.group(1)):
        print("no usable <version> in %s" % path, file=sys.stderr)
        return 1
    old = m.group(1)
    new = bump(old)
    out = text
    for tag in ("version", "versionCountry"):
        out = re.sub(r"<%s>%s</%s>" % (tag, re.escape(old), tag), "<%s>%s</%s>" % (tag, new, tag), out)
    open(path, "w", encoding="utf-8", newline="").write(out)
    print("upgrade manifest version: %s -> %s" % (old, new))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]) if len(sys.argv) == 2 else (print(__doc__) or 2))
