#!/bin/sh
# flags.sh — compile/link flags for components that use libg80app (spec 20 §1).
#
#   $(sdk/c/flags.sh host-cflags)    include flags for hcc
#   $(sdk/c/flags.sh host-libs)      host archive + Homebrew cairo/freetype (link with hcc: ASan/UBSan)
#   $(sdk/c/flags.sh target-cflags)  include flags for xcc
#   $(sdk/c/flags.sh target-lib)     target archive path (an xlink input)
#   $(sdk/c/flags.sh target-xlibs)   library names for after xlink's "--": X11 cairo freetype m rt
#   sdk/c/flags.sh host-lib          host archive path only
#
# Example (target):  xlink out main.o $(flags.sh target-lib) -- $(flags.sh target-xlibs)
# Example (host):    hcc -o t main.c $(flags.sh host-cflags) $(flags.sh host-libs)
# Build the archives first with sdk/c/build.sh (host: sdk/c/build.sh host).
SDK="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$SDK/../.." && pwd)"
BREW="$(brew --prefix 2>/dev/null || echo /opt/homebrew)"
case "${1:-}" in
    host-cflags|target-cflags) echo "-I$SDK" ;;
    host-lib)     echo "$REPO/build/host/sdk/libg80app.a" ;;
    host-libs)    echo "$REPO/build/host/sdk/libg80app.a -L$BREW/lib -lcairo -lfreetype -lm" ;;
    target-lib)   echo "$REPO/build/sdk/libg80app.a" ;;
    target-xlibs) echo "X11 cairo freetype m rt" ;;
    *) echo "usage: flags.sh host-cflags|host-libs|host-lib|target-cflags|target-lib|target-xlibs" >&2; exit 2 ;;
esac
