#!/usr/bin/env bash
# Build shell, launcher, durak, q20, broadsheet and cpstream from monorepo sources
# against build/sysroot, then run symcheck.py on each.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MONOREPO="${G80_MONOREPO:-~/g80_retromod}"
APPS="$MONOREPO/apps"
SDK="$APPS/sdk"
OUT="$HERE/build/apps"

# shellcheck source=toolchain_sysroot.sh
source "$HERE/toolchain_sysroot.sh"

rm -rf "$OUT"
mkdir -p "$OUT/sdk/obj" "$OUT/shell/obj" "$OUT/launcher/obj" "$OUT/durak/obj" "$OUT/q20/obj" "$OUT/broadsheet/obj" "$OUT/cpstream/obj"

echo "=== 0. libg80app.a ==="
SDK_SRCS=(g80_log g80_json g80_keys g80_draw g80_file g80_rng g80app)
SDK_OBJS=()
for s in "${SDK_SRCS[@]}"; do
    xcc -c "$SDK/$s.c" -I"$SDK" -o "$OUT/sdk/obj/$s.o"
    SDK_OBJS+=("$OUT/sdk/obj/$s.o")
done
"$G80_LLVM/llvm-ar" rcs "$OUT/sdk/libg80app.a" "${SDK_OBJS[@]}"

echo "=== 1. shell (AppXMData) ==="
xcc -c "$APPS/shell/shell_core.c" -o "$OUT/shell/obj/shell_core.o"
xcc -c "$APPS/shell/shell_main.c" -o "$OUT/shell/obj/shell_main.o"
xlink "$OUT/shell/AppXMData" -z now "$OUT/shell/obj/shell_core.o" "$OUT/shell/obj/shell_main.o" -- dbus dl
shell_needed_check "$OUT/shell/AppXMData"

echo "=== 2. launcher (g80launcher) ==="
LAUNCHER_SRCS=(launcher shellproto manifest media host ui win_x11 win_headless)
LAUNCHER_OBJS=()
for s in "${LAUNCHER_SRCS[@]}"; do
    xcc -c "$APPS/launcher/$s.c" -I"$SDK" -o "$OUT/launcher/obj/$s.o"
    LAUNCHER_OBJS+=("$OUT/launcher/obj/$s.o")
done
xlink "$OUT/launcher/g80launcher" "${LAUNCHER_OBJS[@]}" "$OUT/sdk/libg80app.a" -- X11 cairo freetype m rt

echo "=== 3. durak ==="
DURAK_SRCS=(durakapp cards durak_engine durak_save)
DURAK_OBJS=()
for s in "${DURAK_SRCS[@]}"; do
    xcc -c "$APPS/durak/$s.c" -I"$APPS/durak" -I"$SDK" -o "$OUT/durak/obj/$s.o"
    DURAK_OBJS+=("$OUT/durak/obj/$s.o")
done
xlink "$OUT/durak/durak" "${DURAK_OBJS[@]}" "$OUT/sdk/libg80app.a" -- X11 cairo freetype m rt

echo "=== 4. q20 ==="
Q20_SRCS=(q20app q20model q20game q20search q20store)
Q20_OBJS=()
for s in "${Q20_SRCS[@]}"; do
    xcc -c "$APPS/q20/$s.c" -I"$APPS/q20" -I"$SDK" -o "$OUT/q20/obj/$s.o"
    Q20_OBJS+=("$OUT/q20/obj/$s.o")
done
xlink "$OUT/q20/q20" "${Q20_OBJS[@]}" "$OUT/sdk/libg80app.a" -- X11 cairo freetype m rt sqlite3

echo "=== 5. broadsheet ==="
BS_SRCS=(bs_app bs_model bs_json bs_store bs_jpeg bs_text bs_video)
BS_OBJS=()
for s in "${BS_SRCS[@]}"; do
    xcc -c "$APPS/broadsheet/$s.c" -I"$APPS/broadsheet" -I"$SDK" -o "$OUT/broadsheet/obj/$s.o"
    BS_OBJS+=("$OUT/broadsheet/obj/$s.o")
done
xlink "$OUT/broadsheet/broadsheet" "${BS_OBJS[@]}" "$OUT/sdk/libg80app.a" -- X11 cairo freetype m rt

echo "=== 6. cpstream ==="
env -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH \
    clang -target i686-linux-gnu -march=i686 -O2 -fPIC -ffreestanding -fno-stack-protector -Wall -Werror \
          -c -o "$OUT/cpstream/obj/cpchacha.o" "$MONOREPO/tools/decodecard/cpchacha.c"
env -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH \
    clang --target=i686-linux-gnu --sysroot="$G80_R" -march=i686 -O2 -fPIC -fno-stack-protector -Wall -Wextra -Werror \
          -Wa,-mrelax-relocations=no -c -o "$OUT/cpstream/obj/cpstream.o" "$MONOREPO/tools/excursion15/cpstream.c"
xlink "$OUT/cpstream/cpstream" "$OUT/cpstream/obj/cpstream.o" "$OUT/cpstream/obj/cpchacha.o" -- pthread

echo "ALL SIX BUILT AND PASSED SYMCHECK"
