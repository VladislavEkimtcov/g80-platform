# apps/ common rules (read before any other spec)

Context: [`gopro.md`](../../gopro.md) is the product spec, [`apps/STATUS.md`](../STATUS.md) holds the measured
facts (M0). These specs override gopro.md where they differ (they are newer and measured).

## The system in one picture

```
UISM (factory) ──D-Bus session bus──► AppXMData shell (C, /app/bin/AppXMData, rootfs)      spec 10
                                        │ owns: bus name app25, the X toplevel 1280x720, kill switch
                                        │ socketpair, text lines "g80shell/1"
                                        ▼
                                      g80launcher (C, /usr_data/g80/launcher/)               spec 30
                                        │ child X window of the shell's toplevel; header + grid
                                        │ per app: socketpair on fd 3, text lines "g80app/1"
                                        ▼
                                      apps/<id>/bin/<exe> (C, libg80app SDK)                  spec 20
                                        q20 (spec 40), durak (spec 50), CarPlay (spec 80); later Python cards
Cards (install / restore / stock / app store): spec 60
```

## Layout on the head unit

```
/app/bin/AppXMData                         shell (installed by the checked installer, spec 60)
/app/g80cp/backup/_app_bin_AppXMData       factory AppXMData (installer backup; sha256 6fd88ebd…)
/usr_data/g80/launcher/g80launcher         launcher binary
/usr_data/g80/launcher/assets/             launcher images (PNG)
/usr_data/g80/apps/<id>/app.json           one folder per app (manifest, spec 30 §4)
/usr_data/g80/apps/<id>/bin/ data/         payload (read-only by convention)
/usr_data/g80/apps/<id>/save/              the only place an app writes
/usr_data/g80/store/<id>/                  controlled Jukebox persistent storage (spec 70 §1, spec 20 §10)
/usr_data/g80/log/                         <name>.log + <name>.log.1, 1 MB each (ring of 2), always on
/usr_data/g80/state/                       small state files (launcher settings, shell counters)
/usr_data/g80/disabled                     kill switch, permanent (spec 10 §2)
```

`/usr_data` is ext4, rw, exec, 27 GB free, owned root; the installer creates `/usr_data/g80` owned
`meego:meego` (all our processes run as `meego`, uid of UISM's children). **OEM Format Jukebox and Factory
Reset both wipe `/usr_data/g80`** (including the launcher, logs, state, and `/usr_data/g80/store/`; see
`docs/70_jukebox_storage.md` §5).

## Screen and fonts

* Front display = X screen `:0`, top 1280x720 (the X screen is 1280x1440: rear display below; ignore it).
* **No status bar is drawn over app 25** (M0): the shell's toplevel covers 0,0-1280,720 and the launcher
  draws its own header in the top **93 px** (same height as the factory status bar). Apps get the content
  area **1280x627 at y=93**; an app whose `app.json` says `"fullscreen": true` gets all **1280x720** and the
  launcher's MENU menu instead (spec 30 §5.2, launcher 1.4.0).
* Fonts: FreeType files `HDR.ttf` (regular) and `HDB.ttf` (bold) from `$G80_FONT_DIR`
  (default `/usr/share/fonts`; host tests: `$G80_FW_DIR/rootfs/usr/share/fonts`). `HDR.ttf` covers
  Cyrillic (`fc-scan`: lang includes `ru`).
* Car sizes: touch targets ≥ 96 px, body text ≥ 30 px, titles 40-44 px.
* Theme (match the factory HMI): background vertical gradient `#06101a` → `#0d2236`; text `#ffffff`;
  secondary text `#9fb3c8`; focus/accent (jog highlight) `#3fa9f5` with a soft glow; pressed `#1f6fb2`;
  warning `#f5a623`; ok `#2ecc71`.

## Keys (names used on every text protocol)

UISM sends hard keys to app 25 as events (M0). Event id → name (status from payload int @20:
0 `press`, 1 `release`, 2 `long`, 3 `long`, 4 `cancel`):

| Event ids | name |
|---|---|
| 81 CCP_BACK, 20 HU_BACK, 38 RRC_BACK | `back` |
| 83 CCP_MENU, 22 HU_MENU, 40 RRC_MENU | `menu` |
| 82 CCP_HOME, 21 HU_HOME, 39 RRC_HOME | `home` (UISM normally handles HOME itself and sends BG) |
| 84/93 TOP_LEFT, 85/94 LEFT, 86/95 DOWN_LEFT, 87/96 UP, 88/97 CENTER, 89/98 DOWN, 90/99 TOP_RIGHT, 91/100 RIGHT, 92/101 DOWN_RIGHT (CCP/RRC) | `ul` `left` `dl` `up` `push` `down` `ur` `right` `dr` |
| 104 CCP_JOG_DIAL_ENCODER, 105 RRC_ENCODER | `jog` with N = event **command** field (signed detents, >0 clockwise); status `press` |
| 103 HU_JOG_DIAL_ENCODER | `tune` with N (command field) |
| 80 HU_TUNE_PRESSED | `tunepush` |
| 28/58/437 SEEK_NEXT (HU/SWRC/CCP), 29/59/438 SEEK_PREV | `seek+` / `seek-` (M0: UISM did **not** deliver HU/SWRC seek to app 25; keep the mapping anyway. Since launcher 1.13.0 the app that has the music gets SEEK from the launcher, spec 30 §12; unless "SEEK controls app music" is off in Settings) |

Line format: `key <name> <status> [<N>]`, e.g. `key push press`, `key jog press 3`, `key jog press -1`.

## Build

* Everything is C99 (`-std=gnu99`), no C++, no Qt, no GLib. Head unit = i686, glibc 2.15.
* `source apps/tools/toolchain.sh` gives `xcc` (cross compile), `xlink <out> <objs...> -- <libs...>`
  (link on the Mac with ld.lld against the factory rootfs + `symcheck`), `hcc` (host clang with ASan/UBSan
  for unit tests). Libraries available to `xlink`: dbus X11 Xext cairo freetype fontconfig png12 sqlite3 m
  rt pthread dl z. Unit versions: libdbus 1.4.20, cairo 1.10, sqlite 3.7.13, freetype 2.4-era, libX11 1.4.
  A function the unit lacks fails the link: that is the check, do not work around it.
* Floating point: both builds use `-ffp-contract=off` (target also `-msse2 -mfpmath=sse`) so C matches
  Python bit for bit in the differential tests. Do not use `-ffast-math`.
* Each component has `apps/<comp>/build.sh` (target build into `apps/build/<comp>/`) and
  `apps/<comp>/test.sh` (host tests, exit 0 = pass). `apps/build/` is a build output, never edited by hand.
* Host libraries for tests: Homebrew cairo, freetype, fontconfig, sqlite (in `$(brew --prefix)`).
* Shared C code lives in `apps/sdk/` (`g80_rng.[ch]` is done and bit-exact with CPython 3's `random`:
  `python3 apps/sdk/test_rng.py`). Do not copy SDK files into your component; include and link them.

## Rules for every agent (AGENTS.md applies)

* Work only inside the directories your spec names. Shared files (`apps/sdk/*`, `apps/tools/toolchain.sh`,
  `apps/specs/*`) belong to their owner; if you need a change there, say so in your final report instead.
* **Never** run `git commit`, `git push`, or anything that writes a physical SD card. Do not stop, use or
  touch emulator instances (another agent owns the emulator; the integrator runs all emulator tests).
* Python tests/oracles run under host Python 3 (`python3`). Guest-side Python (if any) must run on
  Python 2.6 (rules: `games/q20/DESIGN.md` §1.1).
* Every function gets a short contract comment. Robustness rule for all on-car code: nothing may block
  forever, nothing may wait on a child synchronously, every file write is atomic (temp + fsync + rename),
  every input from disk or a socket is validated (lengths, ranges).
* Logging: `apps/sdk/g80_log.[ch]` (spec 20 §8) — bounded ring, never fails the caller.
* Final report: what you built, how to run the tests, what passes, what is not done, and any change you
  need in someone else's file.
