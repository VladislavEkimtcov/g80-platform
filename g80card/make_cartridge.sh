#!/bin/bash
# FROZEN: do not build cards with this script and do not improve it. It is kept only as the reference that
# g80card/tests/parity.sh compares the Python g80card with (AGENTS.md "Versions"). Build cards with
# `python3 -m g80card install` or the desktop installer; fix things in g80card/g80card/.
#
# Known limit, left as it is on purpose: VER below names the 2017 G80 package. It is used only for a card that has
# no .ver of its own (a card's own .ver is found by *.ver, whatever its name). g80card takes the name from the
# update folder instead (card.py find_ver_file), so a 2016 Genesis or another car's package works there.
#
# Build the Apps cartridge (apps/specs/70_cartridge.md sections 2-4, 6):
#
#   apps/tools/make_cartridge.sh <card root> [--arm install|restore|stock] [--no-build] [--no-eject]
#
# <card root> is the root of the card: normally the OEM navigation SD card (mounted on the Mac, e.g.
# "/Volumes/NO NAME"), or any folder that stands for one (emulator image, tests).
#
# Always: builds every app (each apps/<id>/ with a build.sh and an app.json) and replaces <card>/g80apps/
# as a whole (g80apps.new -> swap), carrying g80apps/.installer/ (stash + STATE) across. Never touches
# <card>/Documents/ (the apps' data) or any OEM file.
#
# --arm <action>: also builds the installer payload (shell, "Apps" label, icon, launcher) into
# g80apps/.installer/ and ARMS the card:
#   * first arm (no STATE, or STATE disarmed): the card's own AppUpgrade, .lge.upgrade.xml and *.ver move
#     into g80apps/.installer/stash/, their sha256 go into STATE;
#   * re-arm (STATE armed or disarming): the stash is kept (a file a cut-off disarm already put back at the
#     root is moved back into the stash first); ours are simply written again;
#   * ours at the root: AppUpgrade, the stashed .lge.upgrade.xml with version + 1 (so Update is offered,
#     docs/06 section 2), the stashed .ver re-stamped for those two files. A card with nothing to stash
#     (a USB stick) gets them from the factory update folder.
#   * stock: also g80cp_off at the root (with the card in, the factory SiriusXM Data app runs; spec 10
#     section 2). It stays until the next run without --arm stock.
# The car's installer DISARMS the card after a successful run (spec 70 section 4.3).
#
# Refuses: /, $HOME, the repo; a magic card (AppUpgrade.oem or g80mod/oem_stock: one card, one job); a
# card whose root AppUpgrade is our installer but which has no STATE (our file would be stashed).
# A physical card (/Volumes/*) is ejected at the end (AGENTS.md: sync, diff -rq, cd /, diskutil eject)
# unless --no-eject.
set -euo pipefail
export PYTHONDONTWRITEBYTECODE=1 COPYFILE_DISABLE=1

here=$(cd "$(dirname "$0")" && pwd)
apps=$(cd "$here/.." && pwd)        # g80-platform root (was apps/ in the monorepo)
repo=$apps
src=${G80_UPDATE_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA}
FW=${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}/rootfs
VER=2017_G80_9_2_in_touch_USA.ver      # the reference is 2017-only on purpose, see FROZEN at the top
inst=$apps/core/install
x15=$apps/sdk/python/g80guide
QMP=$apps/tools/qm_patch.py
B=$apps/build
GUIDE_FILES="$inst/guide.py $x15/x15_guide.py $x15/x15_osd.py $x15/x15_ask.py $x15/x15_common.py"
# shellcheck source=toolchain.sh
source "$apps/tools/toolchain.sh"     # shell_needed_check
if command -v sha256sum >/dev/null 2>&1; then sha() { sha256sum "$1" | cut -c1-64; }; else sha() { shasum -a 256 "$1" | cut -c1-64; }; fi
warn() { printf '\n!!!!!!!! WARNING: %s\n\n' "$*" >&2; }
die() { echo "make_cartridge: $*" >&2; exit 1; }

ROOT=""; ARM=""; BUILD=1; EJECT=1
while [ $# -gt 0 ]; do
    case "$1" in
        --arm) ARM=${2:-}; shift 2 ;;
        --no-build) BUILD=""; shift ;;
        --no-eject) EJECT=""; shift ;;
        -*) die "unknown option $1" ;;
        *) [ -z "$ROOT" ] || die "one card root only"; ROOT=$1; shift ;;
    esac
done
[ -n "$ROOT" ] || die "usage: make_cartridge.sh <card root> [--arm install|restore|stock] [--no-build] [--no-eject]"
case "$ARM" in ""|install|restore|stock) ;; *) die "--arm takes install, restore or stock" ;; esac
[ -d "$ROOT" ] || die "no folder $ROOT"
ROOT=$(cd "$ROOT" && pwd)
case "$ROOT" in /|"$HOME"|"$repo"|"$apps"|"$repo"/apps/*) die "refusing card root $ROOT" ;; esac
[ -e "$ROOT/AppUpgrade.oem" ] || [ -e "$ROOT/g80mod/oem_stock" ] && die "$ROOT is a magic card (AppUpgrade.oem / g80mod/oem_stock): one card, one job"
PHYS=""; case "$ROOT" in /Volumes/*) PHYS=1 ;; esac
G=$ROOT/g80apps
I=$G/.installer
STATE=$I/STATE
state_of() { awk '$1=="state" {print $2; exit}' "$STATE" 2>/dev/null || true; }
is_ours() { head -c 400 "$1" 2>/dev/null | grep -q 'G80 Apps: checked installer'; }

# ---------------------------------------------------------------- 0. the card as it is
CARD_STATE=$(state_of)
echo "card $ROOT: ${CARD_STATE:-not armed}"
if [ "$CARD_STATE" = disarming ] && [ -z "$ARM" ]; then
    warn "the card is HALF DISARMED (a power cut during the disarm on the car). Its root holds a mix of the card's
own update files and ours. Run again with --arm install (re-arm, then install again in the car), or put the
stashed files back by hand from g80apps/.installer/stash/ (STATE lists them with their sha256)."
fi
if [ -n "$ARM" ] && { [ -z "$CARD_STATE" ] || [ "$CARD_STATE" = disarmed ]; } && is_ours "$ROOT/AppUpgrade"; then
    die "the root AppUpgrade is our installer but the card has no armed STATE: it would be stashed as the card's own file. Put the card's factory AppUpgrade, .lge.upgrade.xml and .ver back first."
fi
if [ -n "$ARM" ] && [ "$(ls "$ROOT"/*.ver 2>/dev/null | wc -l | tr -d ' ')" -gt 1 ]; then die "more than one .ver at the card root"; fi

# ---------------------------------------------------------------- 1. build
STAGE=$B/cartridge_stage
rm -rf "${STAGE:?}"; mkdir -p "$STAGE/logs" "$STAGE/g80apps"
SKIPPED=""; APP_IDS=""
APP_DIRS=""
for d in "$apps"/*/; do
    d=${d%/}; id=${d##*/}
    [ -f "$d/build.sh" ] && [ -f "$d/app.json" ] && APP_DIRS="$APP_DIRS $id"
done
if [ -n "$ARM" ]; then comps="sdk shell launcher$APP_DIRS"; else comps="sdk$APP_DIRS"; fi
if [ -n "$BUILD" ]; then
    for comp in $comps; do
        echo "== build $comp"
        case "$comp" in sdk) cdir=$apps/sdk/c ;; shell|launcher) cdir=$apps/core/$comp ;; *) cdir=$apps/$comp ;; esac
        if ! bash "$cdir/build.sh" > "$STAGE/logs/$comp.txt" 2>&1; then
            case " sdk shell launcher " in *" $comp "*) tail -5 "$STAGE/logs/$comp.txt" >&2; die "apps/$comp/build.sh failed (log: $STAGE/logs/$comp.txt)" ;; esac
            warn "apps/$comp/build.sh FAILED (log: $STAGE/logs/$comp.txt): $comp is not on the card"
            tail -5 "$STAGE/logs/$comp.txt" >&2 || true
            SKIPPED="$SKIPPED $comp"
        fi
    done
fi

# ---------------------------------------------------------------- 2. stage g80apps/<id>/
for id in $APP_DIRS; do
    case " $SKIPPED " in *" $id "*) continue ;; esac
    d=$B/$id
    if [ ! -f "$d/app.json" ]; then warn "$d/app.json missing: $id is not on the card"; SKIPPED="$SKIPPED $id"; continue; fi
    jid=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["id"])' "$d/app.json") || { warn "$id: bad app.json"; SKIPPED="$SKIPPED $id"; continue; }
    [ "$jid" = "$id" ] || { warn "$id: app.json id is '$jid', not '$id': skipped"; SKIPPED="$SKIPPED $id"; continue; }
    mkdir -p "$STAGE/g80apps/$id"
    (cd "$d" && find . -type f ! -path '*/obj/*' ! -path '*.dSYM/*' ! -name '*.o' ! -name '.*' ! -path './save/*' | while read -r f; do
        mkdir -p "$STAGE/g80apps/$id/$(dirname "$f")"; cp -pX "$f" "$STAGE/g80apps/$id/$f"; done)
    APP_IDS="$APP_IDS $id"
done
[ -n "$APP_IDS" ] || warn "no app is on the card (the launcher shows only Settings)"
# a declared service (app.json "service", launcher 1.6.0, spec 30 section 10) must be on the card and
# executable, or the launcher lists the whole app as a problem
for id in $APP_IDS; do
    se=$(python3 -c 'import json,sys; s=json.load(open(sys.argv[1])).get("service"); print(s.get("exec", "?") if isinstance(s, dict) else ("" if s is None else "?"))' \
         "$STAGE/g80apps/$id/app.json") || die "$id: bad app.json"
    [ -z "$se" ] || [ -x "$STAGE/g80apps/$id/$se" ] || die "$id: the service exec '$se' (app.json) is not on the card or not executable"
done

# ---------------------------------------------------------------- 3. the installer payload (--arm)
LOC=/app/share/AppHomeMenu/localization
IMG=/app/share/images/AppHome/main
TARGETS="/app/bin/AppXMData:AppXMData $LOC/DHAVN_AppHomeScreen_en.qm:DHAVN_AppHomeScreen_en.qm
$LOC/DHAVN_AppHomeScreen_es-na.qm:DHAVN_AppHomeScreen_es-na.qm $LOC/DHAVN_AppHomeScreen_fr-na.qm:DHAVN_AppHomeScreen_fr-na.qm
$IMG/ico_home_180_sxmdata_n.png:ico_home_180_sxmdata_n.png $IMG/ico_home_180_sxmdata_f.png:ico_home_180_sxmdata_f.png
$IMG/ico_home_180_sxmdata_p.png:ico_home_180_sxmdata_p.png
/app/share/AppSettings/qml/DHAVN_AppSettings_Sound_Surround.qml:SurroundPane.qml"
SI=$STAGE/g80apps/.installer
if [ -n "$ARM" ]; then
    SHELL_BIN=$B/shell/AppXMData; LAUNCHER=$B/launcher/g80launcher
    [ -f "$SHELL_BIN" ] && [ -f "$LAUNCHER" ] && [ -f "$B/launcher/VERSION" ] || die "shell / launcher not built"
    file "$SHELL_BIN" | grep -q 'ELF 32-bit LSB.*Intel 80386' || die "$SHELL_BIN is not an i386 ELF"
    file "$LAUNCHER" | grep -q 'ELF 32-bit LSB.*Intel 80386' || die "$LAUNCHER is not an i386 ELF"
    shell_needed_check "$SHELL_BIN" || die "$SHELL_BIN: wrong NEEDED libraries"
    SHELL_V=$(sed -n 's/^#define SHELL_VERSION *"\(.*\)"$/\1/p' "$apps/core/shell/shell_core.h")
    LAUNCHER_V=$(cat "$B/launcher/VERSION")
    [ -n "$SHELL_V" ] && [ -n "$LAUNCHER_V" ] || die "no shell / launcher version"
    for f in "$src/.lge.upgrade.xml" "$src/$VER" "$FW/app/bin/AppXMData"; do [ -f "$f" ] || die "missing $f"; done
    KV=$inst/known_versions.txt
    while read -r kw path h v; do
        [ "$kw" = FACTORY ] || continue
        [ "$(sha "$FW$path")" = "$h" ] || die "FACTORY $path: $KV says $h, the unpacked rootfs has $(sha "$FW$path")"
    done < "$KV"
    mkdir -p "$SI/payload" "$SI/tree/launcher" "$SI/guide" "$SI/tools"
    cp -X "$SHELL_BIN" "$SI/payload/AppXMData"
    cp -X "$apps/core/settings/SurroundPane.qml" "$SI/payload/SurroundPane.qml"; chmod 644 "$SI/payload/SurroundPane.qml"
    # the "Apps" label: no .qm on the card (no OEM bytes, SPLIT_PLAN.md B1); the installer patches the
    # unit's own file (PATCH lines) with this tool and must get the PATCHED hash. Check that hash here
    # against what the tool makes of the factory file.
    cp -X "$QMP" "$SI/tools/qm_patch.py"
    while read -r kw path h v id text; do
        [ "$kw" = PATCHED ] || continue
        got=$(python3 "$QMP" "$FW$path" "$STAGE/patched.tmp" "$id" "$text" >/dev/null && sha "$STAGE/patched.tmp")
        rm -f "$STAGE/patched.tmp"
        [ "$got" = "$h" ] || die "PATCHED $path: $KV says $h, qm_patch.py makes $got of the factory file"
    done < "$KV"
    python3 "$apps/tools/make_icon.py" "$SI/payload" >/dev/null
    cp -X "$LAUNCHER" "$B/launcher/VERSION" "$B/sound/g80-sound" "$SI/tree/launcher/"
    [ -d "$B/launcher/assets" ] && cp -RX "$B/launcher/assets" "$SI/tree/launcher/assets"
    python3 "$apps/tools/cardgen.py" listing "$SI/tree/launcher" "$SI/launcher.list"
    # shellcheck disable=SC2086
    cp -X $GUIDE_FILES "$SI/guide/"
    cp -X "$inst/AppUpgrade" "$STAGE/AppUpgrade"; chmod 755 "$STAGE/AppUpgrade"
    {
        echo "ACTION $ARM"
        grep -E '^(SUPPORTED|FACTORY) ' "$KV"
        if [ "$ARM" = install ]; then echo "VERSION shell $SHELL_V"; echo "VERSION launcher $LAUNCHER_V"; fi
        if [ "$ARM" != stock ]; then
            for tp in $TARGETS; do
                t=${tp%%:*}; p=${tp#*:}
                case "$t" in
                    *.qm) awk -v t="$t" '$1=="PATCHED" && $2==t {$1=""; $2=""; $4=""; sub(/^ +/, ""); gsub(/  +/, " "); print "PATCH " t " " $0; exit}' "$KV"
                          grep -q "^PATCHED $t " "$KV" || die "no PATCHED line for $t in $KV"
                          continue ;;
                esac
                echo "FILE $t payload/$p $(sha "$SI/payload/$p")"
                [ "$t" = /app/bin/AppXMData ] && echo "SELFTEST /app/bin/AppXMData --selftest"
            done
        fi
        if [ "$ARM" = install ]; then
            for d in /usr_data/g80 /usr_data/g80/log /usr_data/g80/state; do echo "MKDIR $d meego:meego 755"; done
            echo "TREE /usr_data/g80/launcher tree/launcher launcher.list"
            for m in disabled disabled.once disabled.auto disabled.auto.last; do echo "UNLINK /usr_data/g80/$m"; done
        fi
    } > "$SI/manifest"
    [ "$ARM" = install ] || rm -rf "${SI:?}/tree" "${SI:?}/launcher.list"
    [ "$ARM" = stock ] && rm -rf "${SI:?}/payload"
    # host checks
    bash -n "$STAGE/AppUpgrade" || die "AppUpgrade syntax"
    # shellcheck disable=SC2046
    python3 "$x15/py26_lint.py" $(for f in $GUIDE_FILES; do echo "$SI/guide/${f##*/}"; done) | tail -1 | grep -q 'py26_lint PASS' || die "py26 lint of the guide files failed"
    if [ "$ARM" = install ]; then
        python3 "$apps/tools/cardgen.py" verify "$SI/tree/launcher" "$SI/launcher.list" || die "launcher listing does not verify"
        grep -q '^SELFTEST /app/bin/AppXMData --selftest$' "$SI/manifest" || die "SELFTEST line missing"
    fi
fi

# ---------------------------------------------------------------- 4. onto the card: g80apps/ swap
[ -d "$ROOT/Documents" ] || mkdir "$ROOT/Documents"
rm -rf "${G:?}.new" "${G:?}.old"
mkdir -p "$G.new"
for id in $APP_IDS; do cp -RX "$STAGE/g80apps/$id" "$G.new/$id"; done
mkdir -p "$G.new/.installer"
# carried across unchanged: the stash, STATE and our earlier root files (armed/)
for keep in stash STATE armed; do if [ -e "$I/$keep" ]; then cp -RX "$I/$keep" "$G.new/.installer/$keep"; fi; done
if [ -n "$ARM" ]; then
    for x in manifest payload tree launcher.list guide tools; do if [ -e "$SI/$x" ]; then cp -RX "$SI/$x" "$G.new/.installer/$x"; fi; done
elif [ -d "$I" ]; then
    # not arming: the payload of an earlier arm stays with the card (an armed card must keep working)
    for x in manifest payload tree launcher.list guide tools; do if [ -e "$I/$x" ]; then cp -RX "$I/$x" "$G.new/.installer/$x"; fi; done
fi
sync
[ -d "$G" ] && mv "$G" "$G.old"
mv "$G.new" "$G"
rm -rf "${G:?}.old"
sync
echo "g80apps/ on the card:${APP_IDS:- (no apps)}"

# ---------------------------------------------------------------- 5. arm
if [ -n "$ARM" ]; then
    mkdir -p "$I/stash"
    if [ -z "$CARD_STATE" ] || [ "$CARD_STATE" = disarmed ]; then
        # first arm: the card's own update files go into the stash
        rm -rf "${I:?}/stash" "${I:?}/armed"; mkdir -p "$I/stash"
        : > "$STATE.new"
        for f in AppUpgrade .lge.upgrade.xml $(cd "$ROOT" && ls *.ver 2>/dev/null); do
            [ -f "$ROOT/$f" ] || continue
            mv "$ROOT/$f" "$I/stash/$f"
            echo "stash $f $(sha "$I/stash/$f")" >> "$STATE.new"
        done
        sync
        echo "first arm: stashed $(awk '{print $2}' "$STATE.new" | tr '\n' ' ')"
    else
        # re-arm: the stash stays; a file a cut-off disarm already put back is moved back into the stash
        grep '^stash ' "$STATE" > "$STATE.new"
        while read -r kw f h; do
            if [ ! -f "$I/stash/$f" ] && [ "$(sha "$ROOT/$f" 2>/dev/null)" = "$h" ]; then mv "$ROOT/$f" "$I/stash/$f"; echo "re-arm: $f back into the stash"; fi
            [ "$(sha "$I/stash/$f")" = "$h" ] || die "stash/$f does not match STATE: the card's own $f is lost; restore it from the OEM card backup"
        done < "$STATE.new"
        echo "re-arm: stash kept"
    fi
    # ours at the root: based on the card's own files (or the factory update folder when it had none)
    SV=$(awk '$1=="stash" && $2 ~ /\.ver$/ {print $2; exit}' "$STATE.new"); SV=${SV:-$VER}
    if [ -f "$I/stash/.lge.upgrade.xml" ]; then cp -X "$I/stash/.lge.upgrade.xml" "$ROOT/.lge.upgrade.xml"; else cp -X "$src/.lge.upgrade.xml" "$ROOT/.lge.upgrade.xml"; fi
    if [ -f "$I/stash/$SV" ]; then cp -X "$I/stash/$SV" "$ROOT/$SV"; else cp -X "$src/$VER" "$ROOT/$SV"; fi
    python3 "$repo/tools/bump_upgrade_version.py" "$ROOT/.lge.upgrade.xml" >/dev/null
    cp -X "$STAGE/AppUpgrade" "$ROOT/AppUpgrade"; chmod 755 "$ROOT/AppUpgrade" 2>/dev/null || true
    python3 "$repo/tools/update_checksum.py" "$ROOT/$SV" AppUpgrade "$ROOT/AppUpgrade" >/dev/null
    python3 "$repo/tools/update_checksum.py" "$ROOT/$SV" .lge.upgrade.xml "$ROOT/.lge.upgrade.xml" >/dev/null
    {
        echo "state armed"
        echo "action $ARM"
        echo "armed $(date +%Y-%m-%dT%H:%M:%S) shell ${SHELL_V} launcher ${LAUNCHER_V}"
        cat "$STATE.new"
        for f in AppUpgrade .lge.upgrade.xml "$SV"; do echo "root $f $(sha "$ROOT/$f")"; done
    } > "$STATE.tmp"
    mv "$STATE.tmp" "$STATE"; rm -f "$STATE.new"
    if [ "$ARM" = stock ]; then
        echo "Apps off: with this card in, the factory SiriusXM Data app runs (spec 10 section 2)" > "$ROOT/g80cp_off"
    fi
    sync
    echo "armed for $ARM: Update offers $(sed -n 's/.*<version>\(.*\)<\/version>.*/\1/p' "$ROOT/.lge.upgrade.xml" | head -1)"
fi
# only arming for install/restore lifts a kill switch; a plain rebuild (no --arm) keeps it (docs/37 H4)
if { [ "$ARM" = install ] || [ "$ARM" = restore ]; } && [ -e "$ROOT/g80cp_off" ]; then rm -f "$ROOT/g80cp_off"; echo "removed g80cp_off (Apps no longer forced off by this card)"; fi
sync

# ---------------------------------------------------------------- 6. physical card: verify and eject
if [ -n "$PHYS" ] && [ -n "$EJECT" ]; then
    sync
    for id in $APP_IDS; do diff -rq -x '._*' "$STAGE/g80apps/$id" "$G/$id" || die "g80apps/$id on the card differs from the build (card NOT ejected)"; done
    if [ -n "$ARM" ]; then
        for x in manifest payload tree guide tools; do [ -e "$SI/$x" ] && { diff -rq -x '._*' "$SI/$x" "$I/$x" || die ".installer/$x differs (card NOT ejected)"; }; done
        cmp -s "$STAGE/AppUpgrade" "$ROOT/AppUpgrade" || die "AppUpgrade at the root differs (card NOT ejected)"
    fi
    cd /
    diskutil eject "$ROOT" || die "eject failed: the card is NOT ready"
    echo "card verified and ejected"
fi

echo
echo "Cartridge ready: $ROOT${ARM:+ (armed: $ARM)}"
echo "  apps   :${APP_IDS:- none}"
if [ -n "$ARM" ]; then echo "  shell $SHELL_V  launcher $LAUNCHER_V  ($(sha "$SHELL_BIN" | cut -c1-12) / $(sha "$LAUNCHER" | cut -c1-12))"; fi
if [ -n "$SKIPPED" ]; then warn "skipped:$SKIPPED"; fi
exit 0
