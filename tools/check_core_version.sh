#!/usr/bin/env bash
# The system version rule (AGENTS.md "Versions"): the g80.core package carries the launcher's number
# (L_VERSION), and that one number is what the car reports, what the desktop app offers ("System 1.6.1 ->
# 1.6.2") and what an app's `requires.core` names. So anything that changes what goes into the core package
# (launcher, shell, the car's installer, the guide, the tools it ships) must raise L_VERSION, or the change
# never reaches a car: the source cannot list two different g80.core packages with the same number.
#
#   tools/check_core_version.sh     exit 0 = fine, 1 = the core changed since the last release tag but
#                                   L_VERSION did not move
#
# Compares HEAD with the newest v<x.y.z> tag (CI checks out the tags). No tag: nothing to compare with.
set -euo pipefail
cd "$(dirname "$0")/.."

ver=$(sed -n 's/^#define L_VERSION *"\(.*\)"$/\1/p' core/launcher/launcher.h)
[ -n "$ver" ] || { echo "check_core_version: no L_VERSION in core/launcher/launcher.h" >&2; exit 1; }
last=$(git tag --list 'v[0-9]*.[0-9]*.[0-9]*' --sort=-v:refname | head -1)
if [ -z "$last" ]; then echo "check_core_version: no release tag yet; L_VERSION $ver"; exit 0; fi

newer=$(printf '%s\n%s\n' "${last#v}" "$ver" | sort -t. -k1,1n -k2,2n -k3,3n | tail -1)
if [ "$ver" != "${last#v}" ]; then
    if [ "$newer" = "$ver" ]; then echo "check_core_version: L_VERSION $ver is newer than $last: fine"; exit 0; fi
    echo "check_core_version: L_VERSION $ver is OLDER than the release $last" >&2; exit 1
fi

# What the core package is made of (g80card/core.py pack_core), tests and docs left out.
changed=$(git diff --name-only "$last" HEAD -- core sdk third_party tools/qm_patch.py tools/make_icon.py tools/cardgen.py \
    ':(exclude)**/test*' ':(exclude)**/*.md' ':(exclude)core/launcher/testapps/**' | head -20)
if [ -z "$changed" ]; then echo "check_core_version: core unchanged since $last (L_VERSION $ver)"; exit 0; fi

cat >&2 <<EOF
check_core_version: the core package changed since $last, but L_VERSION is still $ver.
Raise L_VERSION in core/launcher/launcher.h (patch: a fix nobody sees, e.g. the car's installer; minor: a new
feature an app can require; major: an older card or unit cannot cope). Changed:
$changed
EOF
exit 1
