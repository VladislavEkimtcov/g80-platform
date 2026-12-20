# dbus 1.4.20 public headers (pinned to the head unit's libdbus-1.so.3.5.9)

The head unit ships `/lib/libdbus-1.so.3.5.9` = libdbus 1.4.20 (`strings`), but no headers.
These are the public headers from the upstream release tarball
`https://dbus.freedesktop.org/releases/dbus/dbus-1.4.20.tar.gz`
(sha256 `103bdcd261a13140730b5fa69f56a98ab5c89ba3f0116ea62fcfd639520d5aaf`), copied unchanged,
plus a hand-written `dbus-arch-deps.h` for i686 (configure was not run).
License: AFL 2.1 / GPL v2+ (as upstream).

These are the only dbus headers a target build sees (`tools/toolchain.sh`, `xcc`). The public sysroot also
holds Ubuntu 12.04's libdbus-1-dev 1.4.18 headers; they are kept off the include path, and `build.sh`
runs `dbus_header_check`, which fails if any dbus header comes from anywhere else or does not say 1.4.20.
