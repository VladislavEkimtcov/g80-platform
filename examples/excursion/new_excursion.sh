#!/bin/bash
# Start a new excursion from the template (docs/excursion_cookbook.md).
#
#   examples/excursion/new_excursion.sh <number> <folder>
#
# Copies template/ to <folder> with every name made concrete: xnn -> x<number>, XNN -> X<number>,
# "Excursion NN" -> "Excursion <number>", CARD_VERSION NN.1 -> <number>.1, and the path of this
# g80-platform written into make_card.sh / emulator_e2e.sh (override later with G80_PLATFORM).
# <folder> must not exist yet. Keep your excursions in your own repository, not in g80-platform.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
platform=$(cd "$here/../.." && pwd)
n=${1:?usage: new_excursion.sh <number> <folder>}
dest=${2:?usage: new_excursion.sh <number> <folder>}
case "$n" in *[!0-9]*|'') echo "number: digits only" >&2; exit 2 ;; esac
[ -e "$dest" ] && { echo "$dest exists; refusing" >&2; exit 1; }
mkdir -p "$dest"
for f in AppUpgrade xnn_run.py make_card.sh test_xnn.py emulator_e2e.sh; do
    to=$(printf '%s' "$f" | sed "s/xnn/x$n/g")
    sed -e "s/xnn/x$n/g" -e "s/XNN/X$n/g" -e "s/Excursion NN/Excursion $n/g" -e "s/'NN\.1'/'$n.1'/" \
        -e "s/\"NN\.1\"/\"$n.1\"/" -e "s/ NN / $n /g" -e "s|@PLATFORM@|$platform|g" \
        "$here/template/$f" > "$dest/$to"
    [ -x "$here/template/$f" ] && chmod 755 "$dest/$to"
done
grep -l 'xnn\|XNN\|@PLATFORM@' "$dest"/* && { echo "placeholders left in the files above" >&2; exit 1; }
echo "Excursion $n started in $dest. Next: python3 $dest/test_x$n.py, then read docs/excursion_cookbook.md."
