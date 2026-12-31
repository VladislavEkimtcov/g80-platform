# Spec 20: libg80app, the app SDK (`apps/sdk/`)

Owner: SDK agent. Read `00_common.md`. The public API is **already fixed** in `apps/sdk/g80app.h`,
`g80_json.h`, `g80_log.h` (other agents code against them right now): implement them exactly. Add
functions only if needed, never change a signature; report additions. `g80_rng.[ch]` is done (do not touch).

## 1. Files

```
apps/sdk/g80app.c        g80_init, g80_run, the loop, timers, fd-3 protocol, X backend, headless backend
apps/sdk/g80_draw.c      fonts (FreeType + cairo-ft), text, text_box, buttons, focus ring, background, toast
                         drawing, png load. Usable WITHOUT a g80_app (the launcher uses it with its own loop)
apps/sdk/g80_side.c      the side menu (§7.1); usable without a g80_app, too
apps/sdk/g80_keys.c      key name table (g80_key_name / g80_key_from_name)
apps/sdk/g80_json.c      JSON reader
apps/sdk/g80_log.c       log ring
apps/sdk/g80_jukebox.h   safe Jukebox persistent storage API (§10)
apps/sdk/g80_jukebox.c   safe Jukebox persistent storage implementation (§10)
apps/sdk/build.sh        target: apps/build/sdk/libg80app.a ; host: apps/build/host/sdk/libg80app.a
apps/sdk/test.sh         host tests (all of §9)
apps/sdk/demo/demo.c     a small demo app (buttons, list, text, toast, keys) used by the launcher agent's
                         tests and by the integrator in the emulator; build to apps/build/sdk/demo
```

Build flavours: target (`xcc`, with Xlib backend, `-DG80_TARGET`) and host (`hcc`, `-DG80_HOST`, **no Xlib**:
headless only). Consumers link `libg80app.a` plus `-- X11 cairo freetype m` (target) or Homebrew cairo,
freetype (host). Provide `apps/sdk/flags.sh` that prints the include/link flags for each flavour, so other
components' build scripts can do `$(apps/sdk/flags.sh host-cflags)` etc.

## 2. Environment read by g80_init

| Var | Meaning | Default |
|---|---|---|
| `G80_WID` | X window to draw into (decimal or 0x hex) | none: own 1280x627 toplevel at (0,93), mapped |
| `G80_HEADLESS` | directory for PNG output; no X at all | unset |
| `G80_SCRIPT` | headless input script (§6) | none |
| `G80_LANG` | `en` `ru` `fr` `es` | `en` |
| `G80_PARKED` | `1` (in P), `0` (not in P), unset/`?` (unknown) | unknown (`-1`) |
| `G80_APP_DIR` | app folder (`<medium>/g80apps/<id>`, spec 70) | the current directory |
| `G80_AUDIO` | `1`: the launcher shares out the car's sound (launcher 1.11.0, spec 30 §11; an app asks through its service, no SDK call yet) | unset: play without asking |
| `G80_KEYS` | `1`: SEEK goes to the app that has the music, and a service may ask for buttons of the wheel (launcher 1.13.0, spec 30 §12). Also set while the driver has SEEK for apps switched off: the other buttons are served all the same. `sudo` drops it like every variable of ours | unset: they are the car's |
| `G80_BT` | `1`: `g80_bt()` works, the app on the screen can use the car's Bluetooth (launcher 1.16.0, spec 30 §13); `"bluetooth": "phone"` in `app.json` also allows a serial link to a paired phone (1.17.0) | unset: `g80_bt_there()` = 0 |
| `G80_DATA_DIR` | the app's data folder `<medium>/Documents/<id>` (created if missing); `g80_save_path` lives here | `<app dir>/save` (dev runs only) |
| `G80_FONT_DIR` | HDR.ttf / HDB.ttf | `/usr/share/fonts` |
| `G80_LOG_DIR` | log ring dir (the launcher sets it to `G80_DATA_DIR`: app logs go to the card) | `/usr_data/g80/log` |
| `G80_JUKEBOX_ROOT` | base directory for Jukebox persistent storage (§10); per-app store is `<root>/<app-id>` | `/usr_data/g80/store` |
| fd 3 | launcher socket if `fcntl(3, F_GETFD)` succeeds and it is a socket (`fstat` S_ISSOCK) | none: standalone |

`g80_log_open(NULL, "app-<id>", 1 MB)` is called by `g80_init`. Saves: `g80_write_atomic` (temp + `fsync` +
`rename`) is the helper spec 70 calls `g80_save_atomic`; apps are encouraged, not required, to use it.

`g80_find_file(dir, name)`: the path of a file on the card whose name may have accents, or NULL. The unit's file names are not UTF-8 (`iocharset` euc-kr or
cp949): readdir gives `í` as the one byte `ED`, Korean letters as two bytes, and the UTF-8 name does not open [measured on the unit's kernel in the emulator,
2026-12-29, both settings]. The helper finds the entry and returns a path that opens, often the short name; so a path is not a title, and what readdir says must
not be drawn as it is. `name` is the real name in UTF-8 (from a JSON file) or what readdir said. Two files that fit: NULL and a log line. Static, in the app: no launcher version needed.

## 3. The loop (g80_run)

`poll()` over the X fd (target), fd 3, and the next timer deadline. Order per iteration: read X events
(Expose → redraw; ButtonPress/Motion/Release → on_pointer + tap synthesis; ConfigureNotify ignored), read fd 3
lines (§5), fire due timers, then if a redraw is pending and the app is in the foreground (or has never drawn)
and ≥ 16 ms since the last frame: call on_draw into the back buffer, draw the toast on top, copy to the
window, `XFlush`. After the very first frame: send `ready`.
Monotonic clock: `clock_gettime(CLOCK_MONOTONIC)` (link `rt` on target).

## 4. X backend (target only)

* `XOpenDisplay(NULL)`. With `G80_WID`: use that window; `XSelectInput(ExposureMask | ButtonPressMask |
  ButtonReleaseMask | ButtonMotionMask | StructureNotifyMask)`. (X allows only **one** client to select
  ButtonPress on a window: the launcher must not select it on app windows; spec 30 says so.) Get its size with
  `XGetWindowAttributes` (expect 1280x627, but use what you get).
* Back buffer: an X Pixmap of the window size and depth; `cairo_xlib_surface_create(dpy, pixmap, visual, w, h)`;
  after drawing `XCopyArea` pixmap → window. Recreate on size change.
* Without `G80_WID`: create a 1280x627 toplevel at (0,93), `WM_CLASS` = app id, map it.
* X IO error: log and exit(1) (the launcher shows the grid again).

## 5. fd-3 protocol `g80app/1` (spec 30 §5 is the master copy; summary)

Incoming lines: `hello g80app/1 <lang> <w> <h>`, `fg`, `bg`, `key <name> <status> [<n>]`, `lang <code>`,
`parked <0|1|?>` (launcher 1.8.0: vehicle Park state; updates `g80_is_parked()` and fires `on_parked`),
`ping <n>` (answer `pong <n>` immediately, inside the SDK), `quit`, `menu <id>` (launcher 1.5.0, only for an
`app.json` `menu_item`; the SDK has no callback for it yet, C apps do not declare one; `menu <id> <n>` from launcher 1.12.0 for an item with a `range`). Outgoing: `ready`, `back-handled`,
`back-unhandled`, `title <text>`, `want-fg`, `log <text>`, `pong <n>`, `notice <text>` (launcher 1.10.0) and `menu-value <id> <n>` (1.12.0; both spec 30 §5.2; no SDK call yet).
* `key back press`: call on_key; if the app called `g80_back_unhandled()` during that call send
  `back-unhandled`, else send `back-handled` (the launcher waits ≤ 150 ms for one of the two).
* `bg`: set bg state, call on_bg, stop drawing, suspend timers without `G80_TIMER_BG`. `fg`: resume, on_fg,
  redraw. Start state: foreground (the launcher only starts an app when it opens it).
* `bt <line>`: `on_bt` with the line, without its `bt `. `g80_bt(a, "search 20")` sends one, `g80_bt_there(a)` says whether this launcher has it, and
  `g80_bt_open(path)` connects to the socket of `done connect ok <path>` (non-blocking). What the lines mean: spec 30 §13.
* `quit` or EOF on fd 3: on_quit, then exit(0). A launcher that disappears must not leave the app running.
* Lines ≤ 4096 bytes; longer ones are dropped (logged). Writes are non-blocking with a 64 KB buffer.

## 6. Headless backend (host tests and golden screens)

`G80_HEADLESS=<dir>`: an ARGB32 image surface 1280x627, a virtual clock starting at 0, no X. With
`G80_SCRIPT=<file>` the SDK reads the script line by line after the first frame:

```
wait <ms>                 advance the virtual clock (fire timers in order, redraw as needed)
key <name> <status> [n]   as from the launcher
tap <x> <y>               DOWN + UP at the same point (on_pointer x2, then on_tap)
down|move|up <x> <y>      raw pointer
fg | bg | quit | lang <c> | parked <0|1|?>
shot <name>               force a redraw now and write <dir>/<name>.png
expect-title <text>       fail (exit 3) if the last g80_set_title differs
```

Without a script: draw one frame, write `<dir>/initial.png`, run on_quit, exit 0. Script errors exit 2 with
the line number. Protocol lines the app sends (`ready`, `title …`, `back-unhandled`, …) are appended to
`<dir>/proto.txt`, so tests can check them. `g80_now_ms()` returns the virtual clock.

With a script and a socket on fd 3, both work: the socket is read between the steps of the script (SDK of 1.16.0; before, fd 3 was ignored then).
An app that makes a socket pair **before** `g80_init` (for a helper process) must keep it off number 3 (`fcntl(fd, F_DUPFD, 10)`): started without a
launcher that number can be free, and the SDK then takes the app's own socket for the launcher's and reads its lines (`fd3: unknown line` in the log).
It depends on the system whether 3 is free, so a test can pass on one Mac and fail on another (Diagnostics, 2026-12-31).

## 7. Drawing helpers (g80_draw.c)

* Fonts: FreeType `FT_New_Face` on `<G80_FONT_DIR>/HDR.ttf` / `HDB.ttf`, wrapped with
  `cairo_ft_font_face_create_for_ft_face` (cairo 1.10 API), cached for the process. If a file is missing,
  log once and fall back to `cairo_select_font_face("sans")`.
* `g80_text_box`: UTF-8 aware word wrap (break at spaces; a single word wider than the box is broken by
  characters), lines spaced 1.25 x size, shrink by 2 px steps until it fits or `min_px`; then ellipsis on the
  last line.
* `g80_fill_background`: linear gradient `G80_COL_BG_TOP` → `G80_COL_BG_BOTTOM`.
* `g80_button_draw`: panel `G80_COL_PANEL` (or `fill`), radius 14, label `HDR` centred and fitted;
  pressed: `G80_COL_PRESSED`; disabled: 40 % alpha; focused: `g80_focus_ring` = 3 px `G80_COL_FOCUS` stroke
  plus two wider strokes at 35 % / 15 % alpha (glow).
* Toast: panel at the bottom centre (max 900 px wide, 30 px text), fades out over the last 300 ms.
* `g80_png_load`: `cairo_image_surface_create_from_png` (status checked).

### 7.1 The side menu (g80_side.c, 2026-12-28)

What the MENU key opens, the same in every app (first in Surround; now the launcher's app menu (spec 30 §5.2), Durak, 20 Questions):
a panel 600 px wide at the right edge, the passenger's side too, over the app's own screen, which stays visible and dimmed beside it.

* `g80_side_open(&s, n)`, then `g80_side_draw(cr, &s, rows, y, h)` last in `on_draw`. `y`, `h` = the strip under the app's title
  (0, 627 without one). Rows are 78 px high, 8 in 627 px; more of them scroll, with a bar at the right.
* A row: a label; at the right a value (`Language   English`) or a tick box (`G80_SIDE_CHECK`). Text that is too long gets smaller, then
  is cut. The space under the last row is free: a game shows its record there.
* Keys: the dial and up / down = `g80_side_move` (stops at the ends), push = the selected row. **MENU, BACK, LEFT and a tap beside
  it close it** and do nothing else.
* Touch: `g80_side_drag` from `on_pointer` (pressed look; a finger that moved 20 px scrolls a long menu), `g80_side_hit` from `on_tap`;
  with `s.dragged` set, pick nothing. A tapped row becomes the selected one.
* A toggle keeps the menu open. The first row is one that a push by mistake cannot hurt with (Minimize, Resume).
* `s.style`: five colours, NULL = the blue of the factory's lists.

## 8. Log ring (g80_log.c)

`<dir>/<name>.log`, `O_WRONLY|O_APPEND|O_CREAT`, 0644; before each write check the size (fstat) and when
≥ max rename to `.log.1` (replacing it) and reopen. Each line: local time `YYYY-mm-dd HH:MM:SS.mmm` + text +
`\n`, written with one `write()` (lines cut at 1024 bytes). Creates the directory if missing. Every error is
swallowed. Mirror to stderr if `G80_LOG_STDERR=1`.

## 9. Tests (`test.sh`, host)

* JSON: valid documents (nesting, escapes, unicode, numbers incl. exponents, empty containers), invalid ones
  (trailing comma, bad escape, depth 33, truncated) with the error offset, accessors on wrong types.
* Log: rotation at a small max, 3 rotations keep exactly 2 files, unwritable dir does not crash.
* Keys: every name ↔ enum round trip.
* Headless: build `demo` for the host; scripts that press keys, tap buttons, go bg/fg, quit; check
  `proto.txt` (ready, back-handled/back-unhandled, title) and that PNGs exist and differ where they should;
  timers do not fire in bg; virtual clock ordering of timers.
* fd-3 protocol: run the host demo with a socketpair as fd 3 from a test driver (fork/exec), send
  hello/fg/bg/key/ping/quit, check replies and timing (pong immediate, back-* within 150 ms, exit on EOF).
* Text: `g80_text_box` fits long German/Russian strings into a box (check returned size, no crash).
* The target build must link (`build.sh` uses `xlink` for `demo` against X11 cairo freetype m rt).

## 10. Jukebox storage (`g80_jukebox.h`, `g80_jukebox.c`)

Reusable, fail-safe persistent storage under `/usr_data/g80/store/<app-id>/` (spec 70 §1; measured
platform behavior in `docs/70_jukebox_storage.md`). Standalone header (`#include "g80_jukebox.h"`);
linked in `libg80app.a` with zero extra external dependencies.

* **Root resolution:** `G80_JUKEBOX_ROOT` env override for host/testing; default `/usr_data/g80/store`.
  Per-app store is `<root>/<app-id>/`, created with mode `0755` on write (no symlinks allowed for
  `<app-id>` or entries inside it).
* **Validation:**
  * `app_id`: 1–32 bytes, ASCII `[a-z0-9_-]` only (matching spec 30 §4).
  * Entry `name`: 1–255 bytes, no `/`, no leading `.` (rejects `.`, `..`, `.tmp-*`, `.trash-*`, hidden
    entries), no control characters (`< 0x20` or `0x7f`).
* **Space accounting:** `statvfs()` with a default free-space floor of
  `G80_JUKEBOX_RESERVE_BYTES = 2 GiB` (`2ULL * 1024 * 1024 * 1024`), configurable per call via
  `g80_jb_copy_opts` (`G80_JB_OPT_EXACT_RESERVE`).
* **Atomic staged copy (`g80_jukebox_copy_file`, `g80_jukebox_copy_dir`):**
  1. Upfront space check (`avail_bytes >= need && avail_bytes - need >= reserve`).
  2. Refuse symlinks (`O_NOFOLLOW`) in source and destination.
  3. Refuse to overwrite an existing entry unless `G80_JB_OPT_REPLACE` is set.
  4. Stage into a dot-prefixed `.tmp-<name>-<pid>` entry inside `<root>/<app-id>/` (shortened with a
     hash suffix if `name` is near 255 bytes).
  5. Copy in **256 KiB** chunks (`G80_JUKEBOX_CHUNK_BYTES`), calling optional `progress` callback after
     each chunk; returning non-zero aborts, deletes `.tmp-*`, and returns `G80_JB_ECANCEL`.
  6. Verify written byte count equals source `st_size`, preserve source `mtime`/`atime` when
     `G80_JB_OPT_PRESERVE_MTIME` is set (`futimens`/`utimensat`, mitigating `ext4` `st_ctime` churn),
     `fsync()` every written file and staging directory, atomically `renameat()` into `<name>`, and
     `fsync()` the parent store directory.
  7. When replacing an existing directory (`G80_JB_OPT_REPLACE`), move the old directory to
     `.old-<pid>/<name>` only after the new copy is completely `fsync()`ed, rename the new copy into
     place (rolling back the old directory if that rename fails), `fsync()` parent, then safely remove
     `.old-*`. A power cut between the two renames loses nothing: the next cleanup puts the old one back.
  8. `prepare` (optional, `copy_dir` only) is called with the staging folder before the last `fsync()` and
     the rename: files the app adds there, or times it sets, appear with the copy or not at all.
  9. On the unit's FAT cards a name with characters outside the mount's code page reads with `?` and does not
     open: such a file is opened by its short name (as `g80_find_file` does) and keeps the name `readdir` gave.
* **Safe atomic removal (`g80_jukebox_remove`):** rename `<name>` to `.trash-<name>-<pid>`, `fsync()`
  parent, recursively delete using `openat`/`fstatat(AT_SYMLINK_NOFOLLOW)`/`unlinkat` with `O_NOFOLLOW`
  (never following symlinks outside the directory, matching `core/launcher/appop.c`), `fsync()` parent.
* **Startup orphan cleanup (`g80_jukebox_cleanup`):** put back what a cut replace left in `.old-*` if its name
  is free, then delete leftover `.tmp-*`, `.trash-*` and `.old-*` entries directly inside `<root>/<app-id>/`
  using the same safe remover; leave all other entries untouched.
* **Several processes of one app:** a copy or removal holds a shared `flock()` on the store folder (it ends with
  the process, also by a crash). Cleanup needs the exclusive one; if it cannot have it, it does nothing and
  returns 0. So a screen that starts while the service copies does not delete the copy.
* **Helpers:** `g80_jukebox_strerror`, `g80_jukebox_valid_app_id`, `g80_jukebox_valid_name`,
  `g80_jukebox_root`, `g80_jukebox_space`, `g80_jukebox_dir_size`, `g80_jukebox_exists`,
  `g80_jukebox_copy_file`, `g80_jukebox_copy_dir`, `g80_jukebox_remove`, `g80_jukebox_cleanup`,
  `g80_jukebox_list` (ignores all dot-prefixed entries and symlinks).
* **Error codes:** `0` (`G80_JB_OK`) on success; negative `G80_JB_*` codes (`EINVAL`, `ENOENT`, `EEXIST`,
  `ENOSPC`, `ECANCEL`, `ELOOP`, `EIO`, `ENAMETOOLONG`, `EISDIR`, `ERANGE`) on failure.
* **Caveat:** OEM **Format Jukebox** and **Factory Reset** wipe all of `/usr_data/g80` (spec 00,
  `docs/70_jukebox_storage.md` §5).
