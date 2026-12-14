#!/bin/sh
# flags.sh — compile/link flags for components that use libg80app (spec 20 §1).
#
#   $(apps/sdk/flags.sh host-cflags)    include flags for hcc
#   $(apps/sdk/flags.sh host-libs)      host archive + Homebrew cairo/freetype (link with hcc: ASan/UBSan)
#   $(apps/sdk/flags.sh target-cflags)  include flags for xcc
#   $(apps/sdk/flags.sh target-lib)     target archive path (an xlink input)
#   $(apps/sdk/flags.sh target-xlibs)   library names for after xlink's "--": X11 cairo freetype m rt
#   apps/sdk/flags.sh host-lib          host archive path only
#
# Example (target):  xlink out main.o $(flags.sh target-lib) -- $(flags.sh target-xlibs)
# Example (host):    hcc -o t main.c $(flags.sh host-cflags) $(flags.sh host-libs)
# Build the archives first with apps/sdk/build.sh (host: apps/sdk/build.sh host).
SDK="$(cd "$(dirname "$0")" && pwd)"
APPS="$(dirname "$SDK")"
BREW="$(brew --prefix 2>/dev/null || echo /opt/homebrew)"
case "${1:-}" in
    host-cflags|target-cflags) echo "-I$SDK" ;;
    host-lib)     echo "$APPS/build/host/sdk/libg80app.a" ;;
    host-libs)    echo "$APPS/build/host/sdk/libg80app.a -L$BREW/lib -lcairo -lfreetype -lm" ;;
    target-lib)   echo "$APPS/build/sdk/libg80app.a" ;;
    target-xlibs) echo "X11 cairo freetype m rt" ;;
    *) echo "usage: flags.sh host-cflags|host-libs|host-lib|target-cflags|target-lib|target-xlibs" >&2; exit 2 ;;
esac
