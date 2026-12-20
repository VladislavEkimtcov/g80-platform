#!/bin/bash
# Build the Excursion NN card folder (unit survey; docs/excursion_cookbook.md).
#
#   make_card.sh <output-folder> [factory-update-folder]
#
# The output folder may be the root of a FAT32 SD card or USB drive, or a folder to copy there. Only the
# card's root package files (AppUpgrade, .lge.upgrade.xml, the .ver) and g80xnn/ are written; nothing
# else on it is touched. Refuses an OEM map card and an armed Apps cartridge.
#
# factory-update-folder (or G80_UPDATE_DIR): the official update you downloaded for your own car; the
# card takes its .lge.upgrade.xml (stamped version + 1, so Update is offered) and its .ver (the CRC
# lines of our AppUpgrade and manifest re-stamped). Nothing of it is committed anywhere.
# Runs the host tests first (XNN_IN_TEST=1 skips them).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
PLATFORM=${G80_PLATFORM:-@PLATFORM@}
[ "${PLATFORM#@}" = "$PLATFORM" ] || PLATFORM=$(cd "$here/../../.." && pwd)   # the template in g80-platform
out=${1:?usage: make_card.sh <output-folder> [factory-update-folder]}
src=${2:-${G80_UPDATE_DIR:?set G80_UPDATE_DIR or pass the factory update folder}}
G="$PLATFORM/sdk/python/g80guide"
T="$PLATFORM/tools"
ON_CARD="$here/xnn_run.py $G/x15_osd.py $G/x15_ask.py $G/x15_guide.py $G/x15_common.py"

[ -d "$G" ] || { echo "no g80-platform at $PLATFORM (set G80_PLATFORM)" >&2; exit 1; }
[ -f "$src/.lge.upgrade.xml" ] || { echo "missing $src/.lge.upgrade.xml" >&2; exit 1; }
vers=("$src"/*.ver)
[ "${#vers[@]}" = 1 ] && [ -f "${vers[0]}" ] || { echo "need exactly one .ver in $src" >&2; exit 1; }
ver=$(basename "${vers[0]}")
[ -e "$out/Bin/AppNavi" ] && { echo "$out looks like a map card; refusing" >&2; exit 1; }
if [ -f "$out/g80apps/.installer/STATE" ] && grep -qE '^state (armed|disarming)' "$out/g80apps/.installer/STATE"; then
    echo "$out is an armed Apps cartridge; refusing (its root files belong to the cartridge)" >&2; exit 1
fi

if [ "${XNN_IN_TEST:-0}" != 1 ]; then
    python3 "$here/test_xnn.py" 2>&1 | tail -1 | grep -q '^test_xnn PASS' || { echo "test_xnn failed" >&2; exit 1; }
fi
bash -n "$here/AppUpgrade"
# shellcheck disable=SC2086
python3 "$G/py26_lint.py" $ON_CARD | tail -1 | grep -q '^py26_lint PASS' || { echo "py26_lint failed" >&2; exit 1; }

mkdir -p "$out/g80xnn"
find "$out/g80xnn" -maxdepth 1 -type f -delete           # old code goes; reports/ stays
cp -X "$src/.lge.upgrade.xml" "$out/.lge.upgrade.xml"
python3 "$T/bump_upgrade_version.py" "$out/.lge.upgrade.xml" >/dev/null   # version + 1 (docs/06 section 2)
cp -X "$src/$ver" "$out/$ver"
cp -X "$here/AppUpgrade" "$out/AppUpgrade"
chmod 755 "$out/AppUpgrade"
# shellcheck disable=SC2086
cp -X $ON_CARD "$out/g80xnn/"
python3 -c 'import uuid; print("xnn-" + uuid.uuid4().hex[:12])' > "$out/g80xnn/CARD_ID"
printf 'Excursion NN card %s, built %s\n' \
    "$(sed -n "s/^CARD_VERSION = '\(.*\)'/\1/p" "$here/xnn_run.py")" "$(date '+%Y-%m-%d %H:%M')" > "$out/g80xnn/BUILD.txt"
for f in AppUpgrade .lge.upgrade.xml; do
    python3 "$T/update_checksum.py" "$out/$ver" "$f" "$out/$f" | grep -q 'Updated manifest' \
        || { echo "$ver has no line for $f: this is not the update package the card needs" >&2; exit 1; }
done

echo "Excursion NN card ready in: $out  (id $(cat "$out/g80xnn/CARD_ID"); Update offers $(sed -n 's/.*<version>\(.*\)<\/version>.*/\1/p' "$out/.lge.upgrade.xml" | head -1))"
