#!/usr/bin/env bash
# Build build/sysroot from pinned Ubuntu 12.04 (precise) i386 .deb packages.
# Usage:
#   ./make_sysroot.sh [path/to/precise_i386.tsv]
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LIST="${1:-$HERE/precise_i386.tsv}"
MIRROR="${G80_UBUNTU_MIRROR:-https://old-releases.ubuntu.com/ubuntu}"
DEBS_DIR="$HERE/build/debs"
STAGE="$HERE/build/sysroot.tmp"
OUT="$HERE/build/sysroot"

[ -f "$LIST" ] || { echo "make_sysroot: missing list file $LIST" >&2; exit 1; }
mkdir -p "$DEBS_DIR"
rm -rf "$STAGE"
mkdir -p "$STAGE"

TMP_AR="$(mktemp -d)"
trap 'rm -rf "$TMP_AR"' EXIT

verify_sha256() {
    local file="$1" want="$2" got
    got=$(shasum -a 256 "$file" | awk '{print $1}')
    [ "$got" = "$want" ]
}

unpack_deb() {
    local deb="$1"
    local work="$TMP_AR/work"
    rm -rf "$work"
    mkdir -p "$work"
    (cd "$work" && ar -x "$deb")
    local data=""
    for cand in "$work"/data.tar.*; do
        if [ -f "$cand" ]; then data="$cand"; break; fi
    done
    [ -n "$data" ] || { echo "make_sysroot: no data.tar.* in $deb" >&2; exit 1; }
    case "$data" in
        *.lzma)
            python3 - "$data" "$STAGE" <<'PY'
import lzma, sys, tarfile
with lzma.open(sys.argv[1]) as f:
    with tarfile.open(fileobj=f, mode='r|*') as tf:
        tf.extractall(sys.argv[2])
PY
            ;;
        *)
            tar -xf "$data" -C "$STAGE"
            ;;
    esac
}

count=0
while IFS=$'\t' read -r pkg ver sha url_path; do
    [ -n "${pkg:-}" ] || continue
    case "$pkg" in \#*) continue ;; esac
    deb="$DEBS_DIR/$(basename "$url_path")"
    if [ ! -f "$deb" ] || ! verify_sha256 "$deb" "$sha"; then
        echo "downloading $pkg ($ver)..."
        curl -fsSL "$MIRROR/$url_path" -o "$deb.part"
        if ! verify_sha256 "$deb.part" "$sha"; then
            got=$(shasum -a 256 "$deb.part" | awk '{print $1}')
            rm -f "$deb.part"
            echo "make_sysroot: sha256 mismatch for $pkg: expected $sha, got $got" >&2
            exit 1
        fi
        mv -f "$deb.part" "$deb"
    fi
    unpack_deb "$deb"
    count=$((count + 1))
done < "$LIST"

# Rewrite absolute symlinks inside the sysroot to relative symlinks so host paths are never referenced.
python3 - "$STAGE" <<'PY'
import os, sys
root = os.path.abspath(sys.argv[1])
fixed = 0
for dirpath, dirnames, filenames in os.walk(root):
    for name in dirnames + filenames:
        p = os.path.join(dirpath, name)
        if os.path.islink(p):
            target = os.readlink(p)
            if target.startswith('/'):
                abs_target = os.path.join(root, target.lstrip('/'))
                rel_target = os.path.relpath(abs_target, dirpath)
                os.unlink(p)
                os.symlink(rel_target, p)
                fixed += 1
print('relativized %d absolute symlinks' % fixed)
PY

rm -rf "$OUT"
mv "$STAGE" "$OUT"
echo "make_sysroot OK: unpacked $count packages into $OUT"
