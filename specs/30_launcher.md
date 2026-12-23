# Spec 30: g80launcher (`apps/launcher/`)

Owner: launcher agent. Read `00_common.md`, `10_shell.md` §7 (the shell protocol you speak), `20_sdk.md`
and `apps/sdk/g80app.h` (use the SDK's drawing, JSON, log and key-name code; the SDK's `g80_run` loop is for
apps, the launcher has its own loop). The SDK is being written in parallel: code against the headers; if a
function you need is not implemented yet when you test, stub it locally in a file you delete before the end.

## 1. Files

```
apps/launcher/launcher.c     main, poll loop, timers, modes (§2)
apps/launcher/shellproto.c   g80shell/1 client (spec 10 §7)
apps/launcher/manifest.c     app.json loading + validation (§4)
apps/launcher/media.c        media roots, rw while apps run, card pulled (spec 70 §3, §5)
apps/launcher/host.c         hosting apps: spawn, fd-3 protocol g80app/1 (§5), lifecycle, reaping
apps/launcher/appop.c        wipe an app's data, uninstall it, its info page (§5.4)
apps/launcher/svc.c          services: start at boot, restart cap, card pull, fd-3 protocol g80svc/1 (§10)
apps/launcher/ui.c           header, grid, settings screen, confirm dialog, toasts (cairo)
apps/launcher/win.h + win_x11.c + win_headless.c   window/surface backend (X target, image host)
apps/launcher/build.sh       target -> apps/build/launcher/g80launcher
apps/launcher/test.sh        host tests (§8)
apps/launcher/testapps/      tiny host test apps speaking g80app/1 (built with the SDK host lib); tsvc.sh, a
                             test service speaking g80svc/1
```

## 2. Modes

* **Shell mode** (normal, on the car): `G80_SHELL_FD=3` is the shell socket, `G80_SHELL_WID` the shell's
  toplevel. Create the launcher window as a **child** of that toplevel at (0,0) 1280x720, depth/visual of the
  parent, background `#06101a`, select `ExposureMask | ButtonPressMask | ButtonReleaseMask |
  ButtonMotionMask | StructureNotifyMask`, map it. Send `ready` after the first frame. The shell maps and
  unmaps the toplevel on UISM FG/BG; the launcher never maps or raises toplevels.
* **Standalone mode** (dev on the unit/emulator, no `G80_SHELL_FD`): own 1280x720 toplevel at 0,0, mapped,
  always foreground; X keyboard for keys (arrows = tilts, Return = push, BackSpace = back, Prior/Next =
  jog -1/+1, wheel = jog), `back` on the grid exits.
* **Headless mode** (`G80_HEADLESS=<dir>`, host tests): image surface 1280x720, virtual clock, input script
  like SDK §6 plus `shell <line>` (inject a shell→launcher line) and `expect-sent <line>` (check the last
  launcher→shell line). Apps are spawned for real (host test apps, headless too: the launcher passes
  `G80_HEADLESS=<dir>/app-<id>` to them instead of `G80_WID`).

## 3. Screen

* **Header** (y 0-93), on every screen: left a BACK button (96x77 at 8,8; rounded; a "‹" arrow drawn with
  lines, no font glyph) = same as the BACK key; centre title (HDB 40 px): "Apps" on the grid, the app name
  while an app is open, "Settings" on settings; right the clock `h:MM AM` (HDR 36 px, local time,
  `localtime_r`), redrawn each minute.
* **Grid** (y 93-720): 4 columns x 2 rows per page. Tile 280x250, gaps so the 4 columns are centred; icon
  140x140 (PNG from the manifest, scaled; or a built-in glyph), name (HDR 30 px, centred, fitted), state line
  (HDR 22 px, `G80_COL_TEXT2`; from the app's last `title`). Focused tile: `g80_focus_ring`. Page dots
  (12 px) at y 690 when there is more than one page.
* Tiles, in this order: manifest apps sorted by `order` then `name`, then the built-in **Settings** tile.
* **Settings screen**: rows (96 px high, jog list): "Apps <version>" (info), "Free memory: <n> MB" (info,
  refreshed on open), one row per medium with apps ("SD card: <n> apps", "USB stick: <n> apps", "(in use)"), or
  "Insert the apps card" when no medium has a `g80apps/` folder (spec 70), problems from manifest loading (one row each, warning
  colour), "Turn Apps off" (action). Turn off → confirm dialog: "Turn Apps off?" / "SiriusXM Data comes back
  after a restart." / [Turn off] [Cancel] (Cancel focused). Turn off: write `/usr_data/g80/disabled`
  (atomic), send `off` to the shell, show "Apps is off. Restart the car." until the shell quits us.
* **Starting overlay**: while an opened app has not sent `ready` (max 5 s), the content area shows
  "Starting <name>…" (HDR 36 px, centred).
* Toasts (SDK `g80_toast`-like, drawn by the launcher): "Not enough memory for <name>" etc.

## 4. App manifests (`<medium>/g80apps/<id>/app.json`; media: `/navi`, then every mount under `/rw_data/media/`, spec 70 §3)

```json
{ "id": "q20", "name": "20 Questions", "version": 3, "exec": "bin/q20", "args": [],
  "icon": "data/icon.png", "protocol": "g80app/1", "resident": false, "min_free_mb": 20,
  "order": 10, "lang": ["en", "ru"], "env": {"KEY": "value"} }
```

Rules: `id` must equal the folder name and match `[a-z0-9_-]{1,32}`; `name` 1-40 chars; `exec` relative,
no `..`, must be a regular executable file; `icon` optional (relative PNG); `protocol` `g80app/1` or `none`;
`resident` default false; `fullscreen` default false (§5.2); `close_label` optional, 1-30 characters (§5.2);
`min_free_mb` default 16, clamp 0-400; `order` default 100; `args` ≤ 16 strings;
`env` ≤ 16 string pairs (names `[A-Z0-9_]+`, not `G80_*`, `DISPLAY`, `LD_*`); `service` optional (§10).
Invalid manifest = app skipped +
a problem line ("<folder>: <reason>"). Rescan on every shell `fg` (cheap: ≤ 64 folders, file ≤ 64 KB).

**Changing an app's tile icon.** `icon` points at a PNG inside the app's folder (140x140 RGBA, white line art
on transparent, as the factory tiles). Each app draws its own at build time (in its own repository, for
example `make_icon.py` → `build/data/icon.png`, called by its `build.sh`; well under a second, so nothing is
cached). To change one, edit that app's `make_icon.py`, rebuild and package the app; to use a hand-made
picture, have `build.sh` copy it to `data/icon.png` instead. The launcher reads the icon at every rescan, so
a new card shows it without an install. The "Apps" tile on the home screen is not an app icon: it is part of
the core package's installer payload, drawn by `tools/make_icon.py` (spec 60 §5).

## 5. Hosting (`g80app/1` on fd 3; master copy of the protocol)

Open (tap / push on a tile):
1a. (spec 70 §5, after the memory guard of 1) The app's medium is made writable first (async `sudo -n /bin/mount -n -o remount,rw <root>`,
   at most 3 s), and `<root>/Documents/<id>/` is created. The medium goes back to read-only (sync + remount,ro,
   retried every 5 s) when the last app process from it has been reaped.
1. Memory guard: `/proc/meminfo` MemFree + Buffers + Cached (kernel 2.6.37 has no MemAvailable) in MB; below
   `min_free_mb` → toast, do not start.
2. Create the app window: an X child of the launcher window at (0,93) 1280x627 (a `fullscreen` app: (0,0)
   1280x720, over the header; §5.2), background `#06101a`, **select
   no input on it** (the app selects ButtonPress; X allows one selector). Keep it unmapped.
3. `socketpair`, `fork`; child: `setpgid(0,0)`, `prctl(PR_SET_PDEATHSIG, SIGKILL)` (the app is not in the
   launcher's process group, so the shell's kill of a hung launcher would miss it, and a SIGSTOPped app never
   sees EOF on fd 3; exit at once if the launcher is already gone), chdir to the app folder, fd 3 = socket (only for
   `g80app/1`), stdin `/dev/null`, stdout/stderr → `<root>/Documents/<id>/stderr.log` (`O_TRUNC|O_APPEND`;
   `/dev/null` without the folder; truncated when over 1 MB, checked every 2 s), env: inherited (minus `HOME`,
   `TMPDIR`) + `G80_WID`, `G80_APP_ID`, `G80_APP_DIR` (`<root>/g80apps/<id>`), `G80_DATA_DIR` = `G80_LOG_DIR` =
   `HOME` = `TMPDIR` = `<root>/Documents/<id>` (spec 70 §5: nothing of an app lands on the DIS), `G80_LANG`,
   `G80_FONT_DIR` if set, manifest `env` (its `HOME`/`TMPDIR` are ignored); `execv(<app>/<exec>, [exec, args…])`.
   Card pulled (the root leaves `/proc/mounts`, read every 2 s and on every shell `fg`): SIGKILL the open app
   and every closing child from it, grid, toast "Apps card removed". A card pulled while an app
   runs from it leaves a dead `/navi` mount (udev's own `umount` finds it busy); since launcher 1.9.3 the launcher
   removes it (spec 70 §3). Only if that fails 3 times: "Card removed. Restart the car to use it." (docs/37 H2).
   When an app's process is reaped, its process group is SIGKILLed too: a helper it forked must not keep the
   medium busy (docs/37 H5). Shell `ev 801` / `ev 3211` (power off): settings saved, the app closed
   (quit, SIGTERM after 1 s, SIGKILL after 2 s), so the medium goes back to read-only (docs/37 M8).
4. Send `hello g80app/1 <lang> 1280 627` (`fullscreen`: `1280 720`). Map the window when `ready` arrives or after 3 s.
Lines L→A: `hello …`, `fg`, `bg`, `key <name> <status> [n]`, `lang <code>`, `parked <0|1|?>` (launcher 1.8.0: `1` = in P, `0` = not in P, `?` = unknown; sent right after `hello` and on change, and resent on `fg`), `ping <n>`, `quit`, `menu <id>` (§5.2,
launcher 1.5.0; only to an app whose `app.json` declares that item).
Lines A→L: `ready`, `back-handled`, `back-unhandled`, `title <text>` (≤ 60 chars), `want-fg`, `log <text>`,
`pong <n>`, `park` (§5.1, launcher 1.2.0).

Keys while an app is open: forward every key line from the shell. BACK: forward `key back press`, then wait
≤ 150 ms for `back-handled` / `back-unhandled`; unhandled or no answer → **close** the app. The header BACK
button does the same, as a whole key: `key back press` then `key back release` (launcher 1.2.0; the hard key
sends both). For `protocol: none` apps (no fd 3) BACK closes the app.
Close: unmap + destroy the window at once (the screen shows the grid immediately), send `quit`, SIGTERM the
process group after 2 s, SIGKILL after 4 s. Reap with `waitpid(-1, WNOHANG)` on SIGCHLD only; **never** a
blocking wait. An app that exits by itself, crashes or closes fd 3: grid + toast "<name> stopped" (crash only).
Shell `bg`: send `bg` to the open app; 100 ms later SIGSTOP its process group unless `resident`. Shell `fg`:
SIGCONT first, then `fg`. Only one app is open at a time; opening is only possible from the grid.
`want-fg` from an app while Apps is in the background: send `want-fg` to the shell.
Ping each open app every 10 s; 3 missed pongs → close it (SIGKILL) + toast.

Grid navigation: `jog` ±N moves the focus by N tiles (clamped, no wrap) and the page follows; `left`/`right`
= previous / next page (focus to the same slot); `up`/`down` = row up / down; `push` = open; BACK on the grid
= send `back` to the shell (leave Apps). Touch: tap a tile = open; tap the header BACK = BACK. Settings: jog
moves the row focus, push activates, BACK returns to the grid.

On shell `quit`: close the open app (quit → kill after 2 s), save settings, exit 0 within 2 s.
Logging: `g80_log_open(NULL, "launcher", 1 MB)`; log opens, closes, crashes (exit status/signal), refusals.
Answer the shell's `ping` with `pong`.

**The window exists before the app starts** (launcher 1.9.2): the launcher waits for the X server (`XSync`) after it
made the app's window. Up to 1.9.1 it only flushed, and on a busy unit a quick app (Durak) asked for the window first:
`G80_WID ...: no such window`, exit 1, "Durak stopped". Emulator under load: 1.9.1 lost 5 of 8 starts, 1.9.2 none of 9.

### 5.1 Park (launcher 1.2.0, 2026-12-01; for CarPlay, spec 80 §5)

A `resident` app may answer BACK with `back-handled` and then send `park`: the launcher unmaps its window,
sends it `bg` (no SIGSTOP: resident), shows the grid and keeps it running ("parked"; `expect-state parked=1`).
While parked: keys go to the grid, not to the app; shell `fg`/`bg` are not passed on (it stays in the
background); no pings (as for any app in the background); its tile's state line is its last `title`. Its tile
(tap or push) **unparks** it: map, `fg` (when Apps is in front), app screen. `want-fg` from a parked app
unparks it too (and asks the shell for the front when Apps is in the background). Opening another app ends
the parked one first (one app at a time: `quit` → TERM → KILL as a close) with the toast "<name> closed".
Card pulled: killed like an open app. A non-resident app that sends `park` is closed (as `back-unhandled`).
An older launcher logs `park` as an unknown line and leaves the app open (BACK then does nothing; HOME works).

### 5.2 Fullscreen apps and the app menu (launcher 1.4.0, 2026-12-12; for CarPlay, spec 80 §5)

The app declares it: `"fullscreen": true` in its `app.json`. The launcher then gives it the whole screen (window
(0,0) 1280x720, `hello … 1280 720`; no header, no clock, no header BACK button) and keeps the **MENU** key for
itself: MENU is never forwarded to a fullscreen app. Apps without the flag keep the header, the 1280x627 area
and MENU (forwarded as before).

MENU press on an open fullscreen app opens the **app menu**: the app is hidden as for a park (window unmapped,
`bg`; a non-resident app is SIGSTOPped 100 ms later as for any `bg`), so nothing of it, a video overlay
included, stays over the menu; the screen is the header (title = the app's name) and a box titled with the
app's name (`expect-state screen=menu`, `appmenu=1`):

| Item | Does |
|---|---|
| Back to <name> (focused) | map + `fg` (SIGCONT first): the app as it was. Also: BACK, MENU, the header BACK, a tap outside the box |
| Minimize (only `resident` apps) | park (§5.1): the grid shows, the app keeps running, its tile brings it back |
| `menu_item` / `menu_items` labels (only when declared; launcher 1.5.0 / 1.7.0) | `menu <id>` to the app; returns to the app unless `"stay": true` |
| `close_label`, or "Close <name>" | close (quit → TERM after 2 s → KILL after 4 s), grid |

**The app's own items (launcher 1.5.0 / 1.7.0; CarPlay's menu toggles, spec 80 §5):** `app.json`
`"menu_item": {"id": "<id>", "label": "<label>"}` declares one item; `"menu_items": [...]` (launcher 1.7.0)
declares 1-16 items (`{"id", "label", "stay"?}`; launchers before 1.9.0: 1-6, and they do not list an app with more).
`"menu_more": [...]` (launcher 1.9.0) declares more of the same, shown after them, 16 together at most: an app that
must also show on an older launcher keeps 6 in `menu_items` and puts the rest here (an older one ignores the key). Id as an app id (`[a-z0-9_-]{1,32}`), unique; label 1-30
characters; optional boolean `"stay": true` keeps the menu open after picking (for toggles). When both
`"menu_item"` and `"menu_items"` are present, `"menu_items"` wins (allowing `"menu_item"` to remain for older
launchers). When more than 4 rows are shown, the box scales row height/padding/font so that they fit in the
627 px below the header; more than 7 rows scroll (launcher 1.9.0): the rows follow the focus, or a finger that moves
20 px or more (which then picks nothing), and a bar on the right shows where one is. The launcher sends `menu <id>` on fd 3 (a parked or `bg` app gets it too: the line
is buffered and a SIGSTOPped app reads it after Back's SIGCONT). While the app is open it may update any
declared item's label live with `menu-label <id> <label>` (1-30 characters, valid line). A bad `menu_item`,
`menu_items` or `menu_more` is a manifest problem (the app is not listed). Older launchers ignore unknown keys.

**An app's notice (launcher 1.10.0):** `notice <text>` (1-200 characters, one line) from the open app shows a box in the
style of §5.3: the app's name, the text, one button, OK. For what the driver must know after a choice, e.g. "Restart
the car to apply this change fully." Taken only while Apps is in front and the app is on the screen or under its
menu (which is still there after it). Push, a tap on OK or beside the box, or BACK closes it, or 20 s. Nobody is told
that it closed. The car's own pop-ups go first: one replaces a notice, and a notice does not show over one.
Older launchers log the line and show nothing.

Jog / tilts up-down move the focus, push activates. While the menu shows, shell `bg`/`fg` are not passed on
(the app already has `bg`; `fg` comes with Back) and `want-fg` from the app does not leave the menu. The app
exiting or the card being pulled closes it as usual (grid). A launcher older than 1.4.0 ignores both keys: the
app runs at 1280x627 under the header and gets MENU itself.

### 5.3 The car's pop-ups (launcher 1.9.2, 2026-12-22)

The shell passes on the pop-ups UISM sends to the app in front (spec 10 §3.1). The launcher draws each one over
whatever is on the screen (`expect-state popup=1`; `screen` does not change), where and how the factory apps do: the
box 1062 px wide in the middle, text left, up to 4 buttons on the right (two buttons: OK at 1038,290 and Cancel at
1038,424, the factory's places), first button focused. A longer text makes the box higher, then the text smaller.

* **The open app** is hidden as under its app menu (§5.2: window unmapped, `bg`, SIGSTOP unless resident) so that no
  video overlay stays in front, and comes back after it (map, SIGCONT, `fg`). A key held in the app is canceled
  first (`key <name> cancel`), and the release of a key pressed on the pop-up never reaches the app. An app that is
  parked or under its menu stays so; one that starts or asks for the front meanwhile waits behind the pop-up.
* **Input**: all of it goes to the pop-up. Jog and tilts move the focus (greyed-out buttons are skipped), push or a
  tap picks. For the first 400 ms nothing can be picked: a press that was meant for the app must not start an update.
  A tap beside it closes it only when the car says so (priority 0). MENU does nothing. BACK is the car's own (it
  closes the pop-up); a BACK that does reach the launcher closes it with button 0.
* **Time**: the pop-up's own timeout answers 1 and closes it. A message without buttons goes after 3 s.
* The same pop-up again with a new text (a countdown) replaces it in place; the focus stays.
* Types the factory does not draw (4) are not drawn. Incomplete or damaged `popup-data` shows nothing.
* Plain OK / Cancel buttons have no text of their own: OK, Cancel / Annuler / Cancelar / Отмена.

Not as in the factory: a long list does not scroll (it gets smaller, then ends with "…"), and the picture of type 11
is not shown (its text and buttons are).

### 5.4 The grid's app menu: Pin, App info, Wipe data, Uninstall (launcher 1.10.0, 2026-12-23)

MENU on a focused app tile opens its menu (`expect-state menu=1`; not on the Settings tile, not while an open or
another action is under way). BACK, MENU or a tap beside the box closes it.

| Item | Does |
|---|---|
| Pin / Unpin (focused; launcher 1.3.0) | writes `pinned` into the app's `app.json`; pinned apps sort first |
| App info | a read-only page (`screen=info`; jog scrolls, BACK returns): id, `app.json` version (not the package's: the card does not record that), medium and folder, size of app and data (counting stops after 150 ms: "more than …"), memory needed and free, `resident`, service state, size and last 8 lines of `stderr.log` (bytes that are not plain ASCII shown as `?`) |
| Wipe data | deletes `<root>/Documents/<id>/`, the app stays. No such folder: toast "<name> has no data" |
| Uninstall | deletes `<root>/g80apps/<id>/`. **The data stays**, as when the desktop installer leaves an app out (spec 70 §6), and is there again if the app is put back |

Wipe and Uninstall ask first (Cancel focused; `confirm=2` / `3`). Then (`appop.c`), one action at a time, moved on by
the poll loop, `pending=1` meanwhile (nothing opens):

1. The app, if parked, is closed (quit → TERM 2 s → KILL 4 s) and its service stopped the same way and held. Nothing
   is deleted before both are reaped; not gone after 8 s = failed, nothing changed.
2. The medium is made writable as for an app (spec 70 §5). Read-only card = failed, nothing changed.
3. A forked helper (at most 60 s) first **renames** the folder to `.trash-<id>` beside it, then deletes that. So an app
   or its data is there whole or not at all, also when the card is pulled or the power goes in between: the scan skips
   dot folders, and the next Wipe or Uninstall on that medium clears a leftover. The helper follows no symlink.
4. Rescan, medium back to read-only, toast. After a wipe the service starts again, on its shipped settings.

Card pulled meanwhile: the helper is killed, nothing more is done. Launcher quit: the same, and the medium goes back to
read-only. Host tests: `test.sh ops` and `svc_ops`.

## 6. Settings state

`/usr_data/g80/state/launcher.json` (atomic write): last focused tile id. Read at start; missing/corrupt =
defaults.

## 7. Build

`build.sh`: build the SDK (target) first if needed (`apps/sdk/build.sh`), compile with `xcc`, `xlink
apps/build/launcher/g80launcher … libg80app.a -- X11 cairo freetype m rt`. NEEDED may only contain libraries
from the rootfs (symcheck does that).

## 8. Tests (`test.sh`, host, headless)

Golden-ish PNG checks (exist, non-blank, differ when they should) and protocol traces for:
grid with 0, 3 and 9 apps (paging), focus moves by jog/tilts, open a test app (hello/ready/map), BACK handled
vs unhandled vs no answer (150 ms), app crash → toast + grid, app that ignores quit → SIGKILL after 4 s,
shell bg → app gets `bg` (and is stopped; check with `kill -0` + `/proc`-free method on macOS: use the test
app's own report), fg → SIGCONT + `fg`, memory guard (inject `G80_MEMINFO=<file>` to read a fake meminfo),
invalid manifests (each rule) listed on Settings, turn-off flow writes the file and sends `off`, ping/pong with
the shell, shell `quit` exits within 2 s.

## 9. As built (launcher agent report, 2026-11-30)

* `G80_ROOT` (default `/usr_data/g80`): `disabled`, `state/launcher.json` and the launcher's log dir live under
  it (bounded DIS writes; they work with no card). Apps are found on the media only (spec 70); `G80_APPS_DIR`
  is gone. Test hooks: `G80_MOUNTS`, `G80_MEDIA_ROOTS`, `G80_MOUNT_CMD` (spec 70 §11).
* Extra headless script commands used by the tests: `await ready|exit|app <prefix>|trace <text>`,
  `poll-mounts`, `expect-state` keys `media`, `refs:<medium>`, `rw:<medium>`, `pending`, `parked-state`,
  `expect-trace`, `expect-not`, `mark`, `expect-state k=v`, `check <cmd>`, `sleep <ms>`; trace in `<dir>/trace.txt`.
* Test apps: `apps/launcher/testapps/tapp.c` speaks `g80app/1` raw (no SDK) so it can misbehave on purpose;
  the SDK `demo` is hosted in one case.
* No PNG assets: built-in glyphs (first letter, gear). Launcher texts are English only.

## 10. Services (launcher 1.6.0, 2026-12-16)

A **service** is an app's small companion process that runs without a tap: started at boot, no window, no
screen. The owner's principle stays (spec 70 §1): only the launcher is resident on the unit; a service lives on
the card, runs from it, writes only to the card (`Documents/<id>/`), and goes when the card goes.

**Manifest.** `"service": {"exec": "bin/<x>"}` in `app.json`: `exec` with the rules of the app's `exec`
(relative, no `..`, a regular executable file). Other members of the object are ignored (room to grow, as for
unknown top-level keys); `null` = no service. Not an object, `exec` missing, outside the folder, not found or not
executable = a manifest problem: the whole app is not listed (as a bad `menu_item`). The service gets no `args`.
Older launchers ignore the key: the app works, the service never runs.

**Start.** Never before the launcher's `ready` to the shell (spec 10 M0: the shell's registration and boot
must never wait for anything of ours): the first starts are 1 s after `ready`, from the poll loop, without
waiting for anything. Later scans (a card put in, a rescan on shell `fg`) start the services of new apps at once.
At most 8 services (`L_MAX_SVC`); more = logged, not started. Spawn as for an app (§5 step 3: `fork`,
`setpgid`, `PR_SET_PDEATHSIG` SIGKILL, signals reset, stdin `/dev/null`, fd 3 = socket, env inherited minus
`HOME`/`TMPDIR` + `G80_APP_ID`, `G80_APP_DIR`, `G80_DATA_DIR` = `G80_LOG_DIR` = `HOME` = `<root>/Documents/<id>`,
`G80_LANG`, `G80_FONT_DIR`, manifest `env`) with these differences, all so that **a running service holds
nothing on its medium**: cwd is `/` (not the app folder), stdout/stderr go to RAM, `/tmp/g80svc-<id>.err`
(`O_TRUNC|O_APPEND`, truncated over 256 KB, checked every 2 s), `TMPDIR` = `/tmp`, and the medium is **not**
made writable and `Documents/<id>/` is not created (see `rw` below). So a pulled card can always be unmounted
(docs/37 H2 is only about open apps) and a running service never keeps the SD card rw. Extra variables:
`G80_SERVICE=1`, `G80_SERVICE_RUN=<n>` (1 = first start since the launcher started or the card came in; a
restart counts up). No `G80_WID`. Headless (tests): `G80_HEADLESS=<dir>/svc-<id>`, the `.err` file in `<dir>`
(`G80_SVC_TMP` overrides `/tmp`).

**Lifecycle.** Shell `bg`/`fg` do not touch services (never SIGSTOPped, no pings). Exit status 0 = **done**:
not restarted (a service with nothing to do just exits 0). Any other end (exit ≠ 0, a signal, exec failure 127)
= restarted after 2, 4, 8, 16, 32 s; after **5 restarts** in one launcher run (one boot) it is **left off**:
logged, and Settings shows "<name> service: stopped after 5 restarts" (warning colour) until the car restarts.
Settings also shows one info row per service: running / starting / restarting / done. When a service ends, its
process group is SIGKILLed too (a helper it forked goes with it); a crash puts the last 600 bytes of its stderr
into `launcher.log`. A crashing service never takes the launcher down: it is a child like an app, reaped with
`waitpid(-1, WNOHANG)` after SIGCHLD, its lines are bounded (4 KB) and validated as the apps' are, and nothing
waits on it.

**Card pulled** (the root leaves `/proc/mounts` or its device leaves `/sys/class/block`, §5): its services are
SIGKILLed with the apps (no toast of their own), their slots freed; a card put back starts them again as new
(run 1; the restart count of the boot is kept). An app that leaves the card's `g80apps/` (rescan): its service
gets `quit`, SIGTERM at +2 s, SIGKILL at +4 s. Launcher `quit` (shell quit, SIGTERM, turn-off): `quit` to every
service, SIGTERM at +1 s, SIGKILL at +1.5 s; the launcher still exits within 2 s; nothing is started after.
The launcher dying = SIGKILL (PDEATHSIG). Power off (`ev 801/3211`): services keep running; they hold the card
rw only inside a bounded `rw` window.

**Protocol `g80svc/1` on fd 3** (lines as `g80app/1`: UTF-8, ≤ 4096 bytes, no control bytes). One request at a
time; every request is answered.

| Dir | Line | Meaning |
|---|---|---|
| L→S | `hello g80svc/1 <run>` | first line after the start |
| L→S | `quit` | stop now (TERM / KILL follow) |
| S→L | `open` | open **my own app** (a service cannot open another app) |
| L→S | `ok opened` / `ok unparked` / `ok already` | done; `already` = the app was open (Apps in the background: the launcher sends `want-fg` to the shell) |
| L→S | `busy <why>` | not now, dropped and logged: `app <id>` (another app open or parked), `menu` (its app's menu is up), `screen` (Apps is in front on Settings or a dialog), `starting` (an open is under way), `too-soon` (< 2 s since its last `open`), `off` |
| L→S | `refused [gone]` | memory guard (§5 step 1) or the app is not listed any more |
| S→L | `rw` | make my medium writable for a short write |
| L→S | `rw-ok` / `rw-fail <why>` | within 4 s (`timeout`, `read-only`, `gone`); `rw-ok` holds the medium rw (a refcount, §5 step 1a) |
| S→L | `ro` | done writing; answered `ro-ok`; the medium returns to ro when nothing else needs it |
| L→S | `rw-revoked` | the rw window is over: 10 s after `rw-ok` without `ro` (not renewed by a second `rw`) |
| S→L | `log <text>` | a line into `launcher.log` (with any unknown line: ≤ 200 per run, then dropped) |

**`open` and the one-app rule (§5: one app at a time, the owner's screen first).** The launcher never
interrupts what the owner is doing: when another app is open (in front, parked or under its menu), when Apps is
in front on Settings or a dialog, or while another open is starting, the request is answered `busy …`, logged
and **dropped** (it does not wait: a service that still wants it asks again later, e.g. at the next plug-in).
Otherwise: no app open → the app opens as after a tap (memory guard, medium made rw for it, window, `hello`); its
own app parked → unparked; its own app open → `ok already`. When Apps is in the **background** (the owner is in a
factory screen), the app is opened there (an open screen behind Apps is reset to the grid), it gets `bg` right
after `hello` (and is SIGSTOPped unless resident, as after any `bg`), and the launcher sends `want-fg` to the shell;
UISM decides (spec 10 `want-fg`); the shell's `fg` then brings `fg` (+ SIGCONT).

**Logging** (`launcher.log`): service found, start n (pid), end (exit/signal), restart n of 5 in t ms, left
off, done, card removed, every `open` / `rw` answer that is not plain, the crash stderr tail. Trace lines in
headless mode: `svc-new`, `svc-spawn <id> <n>`, `svc-reap <id> exit=N|signal=N`, `svc-restart`, `svc-off`,
`svc-done`, `svc-stop`, `svc-signal`, `svc-rw`, `svc-ro`, `V> <id> <line>` (to the service), `V< <id> <line>`.
State keys for `expect-state`: `svc:<id>` (`none`, `wait`, `run`, `stopping`, `done`, `off`), `svcruns:<id>`,
`svcrw:<id>` (0, 1 asked, 2 granted).

**Tests** (`apps/launcher/test.sh svc`; test service `testapps/tsvc.sh`): start 1 s after `ready` with the spec
variables, cwd `/`, no remount (`svc_start`); exit 0 = done, never restarted (`svc_done`); crash → restarts at
2/4/8/16/32 s → left off after 5, Settings row, stderr tail in the log (`svc_crash`); card pulled → SIGKILL, put
back → started again (`svc_pull`); `open` from the grid, with another app open (`busy app bb`), on Settings
(`busy screen`), with Apps in the background (`want-fg`, app gets `bg`), with its app parked (`ok unparked`);
`rw`/`ro` (remount rw then ro), the 10 s hold (`rw-revoked`), a failed remount (`rw-fail`); a service that
ignores `quit` and SIGTERM is KILLed and the launcher exits 0 (`svc_quit_stubborn`); invalid `service` values
(`svc_invalid`); the real built CarPlay folder (`svc_carplay`, spec 80 §10).
