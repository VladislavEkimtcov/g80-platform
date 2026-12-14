# shellcheck shell=bash
# Cross toolchain for the G80 head unit (i686, glibc 2.15), adapted from
# apps/tools/toolchain.sh to compile and link against the public Ubuntu 12.04
# (precise) i386 sysroot in tools/sysroot/build/sysroot (no factory rootfs).
#
# Source this file; it defines:
#   xcc <clang args...>                  compile for the head unit (-c ... -o x.o)
#   xlink <out> <objs/archives...> -- <lib names...>
#                                        link an executable against sysroot libs, then symcheck.py
#   symcheck <elf>                       run tools/sysroot/symcheck.py against symbols/
#   elf_needed <elf>                     its NEEDED libraries, one per line
#   shell_needed_check <elf>             the AppXMData shell NEEDs exactly $G80_SHELL_NEEDED
#   hcc <clang args...>                  host (macOS) compile for unit tests, same warnings

if [ -n "${BASH_SOURCE[0]:-}" ]; then
    G80_SYSROOT_TOOL_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
else
    G80_SYSROOT_TOOL_DIR="$(cd "$(dirname "$0")" && pwd)"
fi

G80_R="${G80_R:-$G80_SYSROOT_TOOL_DIR/build/sysroot}"
G80_BREW="$(brew --prefix 2>/dev/null || echo /opt/homebrew)"
G80_LLVM="$G80_BREW/opt/llvm/bin"
G80_LIB32="$G80_R/lib/i386-linux-gnu"
G80_USRLIB32="$G80_R/usr/lib/i386-linux-gnu"
G80_GCCLIB="$G80_R/usr/lib/gcc/i686-linux-gnu/4.6"
G80_LLD="${G80_LLD:-$(command -v ld.lld || echo "$G80_BREW/bin/ld.lld")}"

[ -d "$G80_R/usr/include" ] || { echo "toolchain_sysroot: no sysroot at $G80_R (run make_sysroot.sh)" >&2; return 1 2>/dev/null || exit 1; }
[ -d "$G80_GCCLIB" ] || { echo "toolchain_sysroot: no gcc 4.6 runtime dir at $G80_GCCLIB" >&2; return 1 2>/dev/null || exit 1; }
[ -x "$G80_LLD" ] || { echo "toolchain_sysroot: ld.lld missing (brew install lld)" >&2; return 1 2>/dev/null || exit 1; }

G80_WARN=(-Wall -Wextra -Wno-unused-parameter -Wshadow -Wpointer-arith -Wstrict-prototypes
          -Wmissing-prototypes -Werror=implicit-function-declaration -Werror=return-type)
# Headers come solely from the precise i386 sysroot (CPATH is cleared in xcc so
# host /opt/homebrew/include never leaks ahead of --sysroot).
G80_XINC=(-isystem "$G80_R/usr/include/dbus-1.0"
          -isystem "$G80_USRLIB32/dbus-1.0/include"
          -isystem "$G80_R/usr/include/freetype2"
          -isystem "$G80_R/usr/include/cairo")

xcc() {
    env -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH \
        clang --target=i686-linux-gnu --sysroot="$G80_R" -march=i686 -mtune=generic -std=gnu99 \
              -O2 -g0 -msse2 -mfpmath=sse -ffp-contract=off -fno-stack-protector -fno-omit-frame-pointer \
              -D_GNU_SOURCE -DG80_TARGET=1 -Wa,-mrelax-relocations=no "${G80_WARN[@]}" "${G80_XINC[@]}" "$@"
}

hcc() {
    clang -std=gnu99 -O1 -g -ffp-contract=off -fsanitize=address,undefined -fno-omit-frame-pointer -D_GNU_SOURCE \
          -DG80_HOST=1 "${G80_WARN[@]}" -idirafter "$G80_BREW/include" \
          -idirafter "$G80_BREW/include/freetype2" -idirafter "$G80_BREW/opt/sqlite/include" "$@"
}

_g80_lib() {   # name -> sysroot path of the .so
    case "$1" in
        dbus)       echo "$G80_LIB32/libdbus-1.so.3" ;;
        X11)        echo "$G80_USRLIB32/libX11.so.6" ;;
        Xext)       echo "$G80_USRLIB32/libXext.so.6" ;;
        cairo)      echo "$G80_USRLIB32/libcairo.so.2" ;;
        freetype)   echo "$G80_USRLIB32/libfreetype.so.6" ;;
        fontconfig) echo "$G80_USRLIB32/libfontconfig.so.1" ;;
        png12)      echo "$G80_LIB32/libpng12.so.0" ;;
        sqlite3)    echo "$G80_USRLIB32/libsqlite3.so.0" ;;
        m)          echo "$G80_LIB32/libm.so.6" ;;
        rt)         echo "$G80_LIB32/librt.so.1" ;;
        pthread)    echo "$G80_LIB32/libpthread.so.0" ;;
        dl)         echo "$G80_LIB32/libdl.so.2" ;;
        z)          echo "$G80_LIB32/libz.so.1" ;;
        *) echo "toolchain_sysroot: unknown library '$1'" >&2; return 1 ;;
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
        "$G80_USRLIB32/crt1.o" "$G80_USRLIB32/crti.o" "$G80_GCCLIB/crtbegin.o" \
        "${ins[@]}" "${libs[@]}" \
        "$G80_LIB32/libc.so.6" "$G80_USRLIB32/libc_nonshared.a" "$G80_LIB32/ld-linux.so.2" \
        "$G80_GCCLIB/libgcc.a" "$G80_GCCLIB/crtend.o" "$G80_USRLIB32/crtn.o" || return 1
    "$G80_LLVM/llvm-strip" --strip-all "$out" 2>/dev/null || true
    symcheck "$out"
}

elf_needed() { "$G80_LLVM/llvm-readelf" -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }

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
    python3 "$G80_SYSROOT_TOOL_DIR/symcheck.py" "$1"
}
