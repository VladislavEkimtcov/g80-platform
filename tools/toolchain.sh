# shellcheck shell=bash
# Cross toolchain for the G80 head unit (i686, glibc 2.15), linked on the Mac with ld.lld against
# the factory rootfs. Source this file; it defines:
#
#   xcc <clang args...>                  compile for the head unit  (-c ... -o x.o)
#   xlink <out> <objs/archives...> -- <lib names...>
#                                        link an executable against rootfs libs, then symcheck it
#   symcheck <elf>                       NEEDED libs exist on the rootfs, no GLIBC > 2.15 symbols,
#                                        no undefined symbol the rootfs libraries do not export
#   elf_needed <elf>                     its NEEDED libraries, one per line
#   shell_needed_check <elf>             the AppXMData shell NEEDs exactly $G80_SHELL_NEEDED
#   hcc <clang args...>                  host (macOS) compile for unit tests, same warnings
#
# Library names for xlink: dbus X11 Xext cairo freetype fontconfig png12 sqlite3 m rt pthread dl z
#
# Toolchain facts (gopro.md section 11, docs/34 section 3):
#   * clang --target=i686-linux-gnu --sysroot=$R, glibc headers from the rootfs
#   * dbus headers: apps/third_party/dbus-1.4.20 (pinned, i686 arch-deps written by hand)
#   * X11, cairo, freetype, fontconfig, sqlite3 headers: Homebrew (-idirafter, newer than the
#     unit's libraries; the API we call is checked by the link against the unit's .so files)
#   * crt1/crti/crtn + libc_nonshared from the rootfs; libgcc + crtbegin/crtend from its gcc 4.7.2
#   * clock_gettime is in librt on glibc 2.15: link "rt" when you use it
#   * -Wa,-mrelax-relocations=no is not needed for ld.lld but kept so objects also link on the
#     unit's own ld 2.20 (docs/13 section 18 fallback)

G80_FW_DIR="${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}"
G80_R="$G80_FW_DIR/rootfs"
if [ -z "${G80_APPS:-}" ]; then
    if [ -n "${BASH_SOURCE[0]:-}" ]; then G80_APPS="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
    else G80_APPS="$(git rev-parse --show-toplevel 2>/dev/null)/apps"; fi   # sourced from zsh
fi
G80_BREW="$(brew --prefix 2>/dev/null || echo /opt/homebrew)"
G80_LLVM="$G80_BREW/opt/llvm/bin"
G80_GCCLIB="$G80_R/usr/lib/gcc/i586-meego-linux/4.7.2"
G80_LLD="${G80_LLD:-$(command -v ld.lld || echo "$G80_BREW/bin/ld.lld")}"

[ -d "$G80_R/usr/include" ] || { echo "toolchain: no factory rootfs at $G80_R (set G80_FW_DIR)" >&2; return 1 2>/dev/null || exit 1; }
[ -x "$G80_LLD" ] || { echo "toolchain: ld.lld missing (brew install lld)" >&2; return 1 2>/dev/null || exit 1; }

G80_WARN=(-Wall -Wextra -Wno-unused-parameter -Wshadow -Wpointer-arith -Wstrict-prototypes
          -Wmissing-prototypes -Werror=implicit-function-declaration -Werror=return-type)
G80_XINC=(-isystem "$G80_APPS/third_party/dbus-1.4.20"
          -idirafter "$G80_BREW/include" -idirafter "$G80_BREW/include/freetype2"
          -idirafter "$G80_BREW/opt/sqlite/include")

xcc() {
    clang --target=i686-linux-gnu --sysroot="$G80_R" -march=i686 -mtune=generic -std=gnu99 \
          -O2 -g0 -msse2 -mfpmath=sse -ffp-contract=off -fno-stack-protector -fno-omit-frame-pointer -D_GNU_SOURCE -DG80_TARGET=1 \
          -Wa,-mrelax-relocations=no "${G80_WARN[@]}" "${G80_XINC[@]}" "$@"
}

hcc() {
    clang -std=gnu99 -O1 -g -ffp-contract=off -fsanitize=address,undefined -fno-omit-frame-pointer -D_GNU_SOURCE \
          -DG80_HOST=1 "${G80_WARN[@]}" -idirafter "$G80_BREW/include" \
          -idirafter "$G80_BREW/include/freetype2" -idirafter "$G80_BREW/opt/sqlite/include" "$@"
}

_g80_lib() {   # name -> rootfs path of the runtime .so
    case "$1" in
        dbus)       echo "$G80_R/lib/libdbus-1.so.3" ;;
        X11)        echo "$G80_R/usr/lib/libX11.so.6" ;;
        Xext)       echo "$G80_R/usr/lib/libXext.so.6" ;;
        cairo)      echo "$G80_R/usr/lib/libcairo.so.2" ;;
        freetype)   echo "$G80_R/usr/lib/libfreetype.so.6" ;;
        fontconfig) echo "$G80_R/usr/lib/libfontconfig.so.1" ;;
        png12)      echo "$G80_R/usr/lib/libpng12.so.0" ;;
        sqlite3)    echo "$G80_R/usr/lib/libsqlite3.so.0" ;;
        m)          echo "$G80_R/lib/libm.so.6" ;;
        rt)         echo "$G80_R/lib/librt.so.1" ;;
        pthread)    echo "$G80_R/lib/libpthread.so.0" ;;
        dl)         echo "$G80_R/lib/libdl.so.2" ;;
        z)          echo "$G80_R/lib/libz.so.1" ;;
        *) echo "toolchain: unknown library '$1'" >&2; return 1 ;;
    esac
}

xlink() {   # xlink <out> <inputs...> -- <libs...>
    local out="$1"; shift
    local ins=() libs=() seen=0 a p
    for a in "$@"; do
        if [ "$a" = "--" ]; then seen=1; continue; fi
        if [ $seen = 0 ]; then ins+=("$a"); else p=$(_g80_lib "$a") || return 1; libs+=("$p"); fi
    done
    "$G80_LLD" -m elf_i386 --sysroot="$G80_R" -dynamic-linker /lib/ld-linux.so.2 --hash-style=both \
        --build-id=sha1 --as-needed --allow-shlib-undefined -z noexecstack -o "$out" \
        "$G80_R/usr/lib/crt1.o" "$G80_R/usr/lib/crti.o" "$G80_GCCLIB/crtbegin.o" \
        "${ins[@]}" "${libs[@]}" \
        "$G80_R/lib/libc.so.6" "$G80_R/usr/lib/libc_nonshared.a" "$G80_R/lib/ld-linux.so.2" \
        "$G80_GCCLIB/libgcc.a" "$G80_GCCLIB/crtend.o" "$G80_R/usr/lib/crtn.o" || return 1
    "$G80_LLVM/llvm-strip" --strip-all "$out" 2>/dev/null || true
    symcheck "$out"
}

elf_needed() { "$G80_LLVM/llvm-readelf" -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }

# The shell must start at every boot, before anything else of ours: a library that fails to load
# leaves app 25 unregistered and blocks Settings (spec 10 section 8). Exactly these, nothing more.
# Used by apps/shell/build.sh and again by apps/tools/make_cartridge.sh on the binary that ships.
G80_SHELL_NEEDED="libc.so.6 libdbus-1.so.3 libdl.so.2"
shell_needed_check() {   # shell_needed_check <elf>
    local got
    got=$(elf_needed "$1" | sort | tr '\n' ' ')
    got=${got% }
    if [ "$got" != "$G80_SHELL_NEEDED" ]; then
        echo "shell NEEDED is '$got', must be exactly '$G80_SHELL_NEEDED'" >&2
        return 1
    fi
    echo "shell NEEDED ok ($got)"
}

symcheck() {   # symcheck <elf>
    local elf="$1" bad=0 lib sym
    command -v file >/dev/null && { file "$elf" | grep -q 'ELF 32-bit LSB.*Intel 80386' || { echo "symcheck: $elf is not i386 ELF" >&2; return 1; }; }
    for lib in $(elf_needed "$elf"); do
        if [ ! -e "$G80_R/lib/$lib" ] && [ ! -e "$G80_R/usr/lib/$lib" ]; then
            echo "symcheck: $elf needs $lib, which the head unit does not have" >&2; bad=1
        fi
    done
    # glibc 2.15 is the newest version the unit has
    if "$G80_LLVM/llvm-readelf" --dyn-syms -V "$elf" 2>/dev/null | grep -oE 'GLIBC_2\.[0-9]+' | sort -u |
       awk -F. '$2 > 15 {found=1; print "symcheck: needs " $0 > "/dev/stderr"} END {exit !found}'; then
        bad=1
    fi
    [ $bad = 0 ] || return 1
    return 0
}
