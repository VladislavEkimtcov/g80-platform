# shellcheck shell=bash
# Cross toolchain for the G80 head unit (i686, glibc 2.15), linked on the Mac with ld.lld against
# the public Ubuntu 12.04 (precise) i386 sysroot in tools/sysroot/build/sysroot (or the factory rootfs
# when G80_FW_DIR is set and G80_SYSROOT=rootfs). Source this file; it defines:
#
#   xcc <clang args...>                  compile for the head unit  (-c ... -o x.o)
#   xlink <out> <objs/archives...> -- <lib names...>
#                                        link an executable against sysroot libs, then symcheck it
#   symcheck <elf>                       run tools/sysroot/symcheck.py against tools/sysroot/symbols/
#   elf_needed <elf>                     its NEEDED libraries, one per line
#   shell_needed_check <elf>             the AppXMData shell NEEDs exactly $G80_SHELL_NEEDED
#   hcc <clang args...>                  host (macOS) compile for unit tests, same warnings
#
# Library names for xlink: dbus X11 Xext cairo freetype fontconfig png12 sqlite3 m rt pthread dl z
#
# Toolchain facts (gopro.md section 11, docs/34 section 3):
#   * clang --target=i686-linux-gnu --sysroot=$R, glibc headers from the sysroot (or rootfs)
#   * dbus headers: third_party/dbus-1.4.20 only (pinned to the unit's libdbus, i686 arch-deps written by hand).
#     The sysroot's Ubuntu 1.4.18 headers are deliberately NOT on the include path; dbus_header_check proves it.
#   * X11, cairo, freetype, fontconfig, sqlite3 headers: from the sysroot (or Homebrew -idirafter in rootfs mode;
#     the API we call is checked by the link against the unit's .so files)
#   * crt1/crti/crtn + libc_nonshared from the sysroot (lib/i386-linux-gnu, usr/lib/i386-linux-gnu);
#     libgcc + crtbegin/crtend from its gcc 4.6 (or gcc 4.7.2 in rootfs mode)
#   * clock_gettime is in librt on glibc 2.15: link "rt" when you use it
#   * -Wa,-mrelax-relocations=no is not needed for ld.lld but kept so objects also link on the
#     unit's own ld 2.20 (docs/13 section 18 fallback)

if [ -z "${G80_REPO:-}" ]; then
    if [ -n "${BASH_SOURCE[0]:-}" ]; then G80_REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
    else G80_REPO="$(git rev-parse --show-toplevel 2>/dev/null)"; fi   # sourced from zsh
fi
G80_BREW="$(brew --prefix 2>/dev/null || echo /opt/homebrew)"
G80_LLVM="$G80_BREW/opt/llvm/bin"
G80_LLD="${G80_LLD:-$(command -v ld.lld || echo "$G80_BREW/bin/ld.lld")}"

if [ "${G80_SYSROOT:-}" = "rootfs" ] && [ -n "${G80_FW_DIR:-}" ]; then
    G80_R="$G80_FW_DIR/rootfs"
    G80_LIB32="$G80_R/lib"
    G80_USRLIB32="$G80_R/usr/lib"
    G80_PNG12="$G80_USRLIB32/libpng12.so.0"
    G80_GCCLIB="$G80_R/usr/lib/gcc/i586-meego-linux/4.7.2"
    [ -d "$G80_R/usr/include" ] || { echo "toolchain: no factory rootfs at $G80_R (check G80_FW_DIR)" >&2; return 1 2>/dev/null || exit 1; }
    [ -d "$G80_GCCLIB" ] || { echo "toolchain: no gcc 4.7.2 runtime dir at $G80_GCCLIB" >&2; return 1 2>/dev/null || exit 1; }
    G80_XINC=(-isystem "$G80_REPO/third_party/dbus-1.4.20"
              -idirafter "$G80_BREW/include" -idirafter "$G80_BREW/include/freetype2"
              -idirafter "$G80_BREW/opt/sqlite/include")
else
    G80_R="${G80_R:-$G80_REPO/tools/sysroot/build/sysroot}"
    G80_LIB32="$G80_R/lib/i386-linux-gnu"
    G80_USRLIB32="$G80_R/usr/lib/i386-linux-gnu"
    G80_PNG12="$G80_LIB32/libpng12.so.0"
    G80_GCCLIB="$G80_R/usr/lib/gcc/i686-linux-gnu/4.6"
    [ -d "$G80_R/usr/include" ] || { echo "toolchain: no sysroot at $G80_R (run tools/sysroot/make_sysroot.sh)" >&2; return 1 2>/dev/null || exit 1; }
    [ -d "$G80_GCCLIB" ] || { echo "toolchain: no gcc 4.6 runtime dir at $G80_GCCLIB" >&2; return 1 2>/dev/null || exit 1; }
    # dbus: the vendored 1.4.20 headers only. The sysroot's dbus-1.0 dirs (Ubuntu 1.4.18) stay off the path.
    G80_XINC=(-isystem "$G80_REPO/third_party/dbus-1.4.20"
              -isystem "$G80_R/usr/include/freetype2"
              -isystem "$G80_R/usr/include/cairo")
fi
[ -x "$G80_LLD" ] || { echo "toolchain: ld.lld missing (brew install lld)" >&2; return 1 2>/dev/null || exit 1; }

G80_WARN=(-Wall -Wextra -Wno-unused-parameter -Wshadow -Wpointer-arith -Wstrict-prototypes
          -Wmissing-prototypes -Werror=implicit-function-declaration -Werror=return-type)

xcc() {
    env -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH \
        clang --target=i686-linux-gnu --sysroot="$G80_R" -march=i686 -mtune=generic -std=gnu99 \
              -O2 -g0 -msse2 -mfpmath=sse -ffp-contract=off -fno-stack-protector -fno-omit-frame-pointer -D_GNU_SOURCE -DG80_TARGET=1 \
              -Wa,-mrelax-relocations=no "${G80_WARN[@]}" "${G80_XINC[@]}" "$@"
}

hcc() {
    env -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH \
        clang -std=gnu99 -O1 -g -ffp-contract=off -fsanitize=address,undefined -fno-omit-frame-pointer -D_GNU_SOURCE \
              -DG80_HOST=1 "${G80_WARN[@]}" -idirafter "$G80_BREW/include" \
              -idirafter "$G80_BREW/include/freetype2" -idirafter "$G80_BREW/opt/sqlite/include" "$@"
}

_g80_lib() {   # name -> sysroot path of the runtime .so
    case "$1" in
        dbus)       echo "$G80_LIB32/libdbus-1.so.3" ;;
        X11)        echo "$G80_USRLIB32/libX11.so.6" ;;
        Xext)       echo "$G80_USRLIB32/libXext.so.6" ;;
        cairo)      echo "$G80_USRLIB32/libcairo.so.2" ;;
        freetype)   echo "$G80_USRLIB32/libfreetype.so.6" ;;
        fontconfig) echo "$G80_USRLIB32/libfontconfig.so.1" ;;
        png12)      echo "$G80_PNG12" ;;
        sqlite3)    echo "$G80_USRLIB32/libsqlite3.so.0" ;;
        m)          echo "$G80_LIB32/libm.so.6" ;;
        rt)         echo "$G80_LIB32/librt.so.1" ;;
        pthread)    echo "$G80_LIB32/libpthread.so.0" ;;
        dl)         echo "$G80_LIB32/libdl.so.2" ;;
        z)          echo "$G80_LIB32/libz.so.1" ;;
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
    env -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH \
        "$G80_LLD" -m elf_i386 --sysroot="$G80_R" -dynamic-linker /lib/ld-linux.so.2 --hash-style=both \
            --build-id=sha1 --as-needed --allow-shlib-undefined -z noexecstack -o "$out" \
            "$G80_USRLIB32/crt1.o" "$G80_USRLIB32/crti.o" "$G80_GCCLIB/crtbegin.o" \
            "${ins[@]}" "${libs[@]}" \
            "$G80_LIB32/libc.so.6" "$G80_USRLIB32/libc_nonshared.a" "$G80_LIB32/ld-linux.so.2" \
            "$G80_GCCLIB/libgcc.a" "$G80_GCCLIB/crtend.o" "$G80_USRLIB32/crtn.o" || return 1
    "$G80_LLVM/llvm-strip" --strip-all "$out" 2>/dev/null || true
    symcheck "$out"
}

# Every dbus header a target build sees must come from third_party/dbus-1.4.20 and say 1.4.20 (the unit's
# libdbus-1.so.3.5.9), never the sysroot's Ubuntu 1.4.18. Run by build.sh before anything is compiled.
dbus_header_check() {
    local deps bad ver
    deps=$(printf '#include <dbus/dbus.h>\n' | xcc -x c -M - 2>&1) || { echo "dbus_header_check: $deps" >&2; return 1; }
    bad=$(printf '%s\n' "$deps" | tr ' \\' '\n\n' | grep -i 'dbus' | grep -v "^$G80_REPO/third_party/dbus-1.4.20/" | grep -v '^-:$' || true)
    if [ -n "$bad" ]; then
        echo "dbus_header_check: dbus headers from outside third_party/dbus-1.4.20:" >&2
        printf '  %s\n' $bad >&2
        return 1
    fi
    ver=$(printf '#include <dbus/dbus.h>\nDBUS_VERSION_STRING\n' | xcc -x c -E -P - | tail -1)
    if [ "$ver" != '"1.4.20"' ]; then
        echo "dbus_header_check: headers say $ver, the unit's libdbus is 1.4.20" >&2
        return 1
    fi
}

elf_needed() { "$G80_LLVM/llvm-readelf" -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }

# The shell must start at every boot, before anything else of ours: a library that fails to load
# leaves app 25 unregistered and blocks Settings (spec 10 section 8). Exactly these, nothing more.
# Used by core/shell/build.sh and again by g80card/make_cartridge.sh on the binary that ships.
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
    python3 "$G80_REPO/tools/sysroot/symcheck.py" \
        --symbols "$G80_REPO/tools/sysroot/symbols" \
        --readelf "${G80_READELF:-$G80_LLVM/llvm-readelf}" \
        "$1"
}
