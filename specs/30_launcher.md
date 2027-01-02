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
apps/launcher/audio.c        which app may use the car's sound (§11)
apps/launcher/keys.c         SEEK for the app that has the music, the wheel's other buttons for who asks (§12)
apps/launcher/keydev.c       "g80launcher --keys": the process that holds the car's button device for keys.c (§12)
apps/launcher/bt.c           the car's Bluetooth for the app on the screen (§13)
apps/launcher/btdev.c        "g80launcher --bt": the process that has the Bluetooth module for bt.c (§13)
apps/launcher/switcher.c     hold MENU: switch between the apps used last (§5.6)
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
  while an app is open, "Settings" and "Services" on theirs; right the clock `h:MM AM` (HDR 36 px, local time,
  `localtime_r`), redrawn each minute.
* **Grid** (y 93-720): 4 columns x 2 rows per page. Tile 280x250, gaps so the 4 columns are centred; icon
  140x140 (PNG from the manifest, scaled; or a built-in glyph), name (HDR 30 px, centred, fitted), state line
  (HDR 22 px, `G80_COL_TEXT2`; from the app's last `title`). Focused tile: `g80_focus_ring`. Page dots
  (12 px) at y 690 when there is more than one page.
* Tiles, in this order (launcher 1.22.0): pinned apps first, then apps listed in `<medium>/g80apps/.order.json`
  (`{"order": ["id", ...]}` — the first medium with that file wins), then any remaining apps alphabetically by
  `name` (case-insensitive, tie-break `name`, then `id`), then the built-in **Settings** tile. The `app.json`
  `order` field is still parsed for compatibility but no longer overrides alphabetical default ordering.
* **Settings screen**: rows (96 px high, jog list; read anew each time it opens). First one row with three values: "Launcher <version>", "Mem <n> MB" (free memory) and
  "Apps <n>" (all media together). Then warnings: "Insert the apps card" when no medium has a `g80apps/` folder (spec 70), problems from manifest loading and media (one row
  each). Then "Services >" (when there are any), with "<n> stopped" in the warning colour while a service is left off (§10); "SEEK controls app music" (on/off, §12); "Turn Apps off"
  (action). Turn off → confirm dialog: "Turn Apps off?" / "SiriusXM Data comes back
  after a restart." / [Turn off] [Cancel] (Cancel focused). Turn off: write `/usr_data/g80/disabled`
  (atomic), send `off` to the shell, show "Apps is off. Restart the car." until the shell quits us.
* **Services screen** (1.20.0; state `services`): a row per service (§10), the same list with the same keys. BACK goes to Settings, on the row "Services".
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
`env` ≤ 16 string pairs (names `[A-Z0-9_]+`, not `G80_*`, `DISPLAY`, `LD_*`); `service` optional (§10);
`bluetooth` default false: the app may ask for the car's Bluetooth (§13).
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
`pong <n>`, `park` (§5.1, launcher 1.2.0), `home` (launcher 1.24.0: app has `G80_HOME=1` in env; while in front and not parked/under a menu or pop-up, forwards `home` to the shell so UISM switches to the car's home screen and sends `BG` back through the normal path without changing launcher state locally). Both ways: `bt …` (§13, launcher 1.16.0).

Keys while an app is open: forward every key line from the shell. BACK: forward `key back press`, then wait
≤ 150 ms for `back-handled` / `back-unhandled`; unhandled or no answer → **close** the app. The header BACK
button does the same, as a whole key: `key back press` then `key back release` (launcher 1.2.0; the hard key
sends both). For `protocol: none` apps (no fd 3) BACK closes the app.
Close: unmap + destroy the window at once (the screen shows the grid immediately), send `quit`, SIGTERM the
process group after 2 s, SIGKILL after 4 s. Reap with `waitpid(-1, WNOHANG)` on SIGCHLD only; **never** a
blocking wait. An app that exits by itself, crashes or closes fd 3: grid + toast "<name> stopped" (crash only).
Shell `bg`: send `bg` to the open app; 100 ms later SIGSTOP its process group unless `resident`. Shell `fg`:
SIGCONT first, then `fg`. Only one app is open at a time, and one parked app may run on beside it (§5.5); opening is only
possible from the grid or by an app's own service (§10).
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
unparks it too (and asks the shell for the front when Apps is in the background). Opening another app puts the
parked one on the side (§5.5, launcher 1.11.0; before that it was ended, toast "<name> closed").
Card pulled: killed like an open app. A non-resident app that sends `park` is closed (as `back-unhandled`).
An older launcher logs `park` as an unknown line and leaves the app open (BACK then does nothing; HOME works).

### 5.2 Fullscreen apps and the app menu (launcher 1.4.0, 2026-12-12; for CarPlay, spec 80 §5)

The app declares it: `"fullscreen": true` in its `app.json`. The launcher then gives it the whole screen (window
(0,0) 1280x720, `hello … 1280 720`; no header, no clock, no header BACK button) and keeps the **MENU** key for
itself: MENU is never forwarded to a fullscreen app. Apps without the flag keep the header, the 1280x627 area
and MENU (forwarded as before).

MENU (from launcher 1.14.0 on its release, §5.6; before, on its press) on an open fullscreen app opens the **app menu**: the app is hidden as for a park (window unmapped,
`bg`; a non-resident app is SIGSTOPped 100 ms later as for any `bg`), so nothing of it, a video overlay
included, stays over the menu; the screen is the header (title = the app's name) and, from launcher 1.15.0, the SDK's **side menu**
(spec 20 §7.1) at the right; at the left, where the app was, its icon and "Touch here to go back" (before 1.15.0: a box in the
middle). `expect-state screen=menu`, `appmenu=1`:

| Item | Does |
|---|---|
| Minimize (only `resident` apps; focused) | park (§5.1): the grid shows, the app keeps running, its tile brings it back |
| Back to <name> (only apps that are not `resident`; focused. Before launcher 1.12.1: every app, above Minimize) | map + `fg` (SIGCONT first): the app as it was. For every app also: BACK, MENU, tilt left (1.15.0), the header BACK, a tap beside the menu |
| `menu_item` / `menu_items` labels (only when declared; launcher 1.5.0 / 1.7.0) | `menu <id>` to the app; returns to the app unless `"stay": true` |
| `close_label`, or "Close <name>" | close (quit → TERM after 2 s → KILL after 4 s), grid |

**The app's own items (launcher 1.5.0 / 1.7.0; CarPlay's menu toggles, spec 80 §5):** `app.json`
`"menu_item": {"id": "<id>", "label": "<label>"}` declares one item; `"menu_items": [...]` (launcher 1.7.0)
declares 1-16 items (`{"id", "label", "stay"?, "range"?}`; launchers before 1.9.0: 1-6, and they do not list an app with more).
`"menu_more": [...]` (launcher 1.9.0) declares more of the same, shown after them, 16 together at most: an app that
must also show on an older launcher keeps 6 in `menu_items` and puts the rest here (an older one ignores the key). Id as an app id (`[a-z0-9_-]{1,32}`), unique; label 1-30
characters; optional boolean `"stay": true` keeps the menu open after picking (for toggles). When both
`"menu_item"` and `"menu_items"` are present, `"menu_items"` wins (allowing `"menu_item"` to remain for older
launchers). More than 8 rows scroll (launcher 1.9.0; 7 before 1.15.0): the rows follow the focus, or a finger that moves
20 px or more (which then picks nothing), and a bar on the right shows where one is. A tapped row gets the focus (1.15.0).
A `"stay": true` item whose label is `<name>: On` or `<name>: Off` is shown as the name and a tick box, any other
`<name>: <value>` as the name and the value at the right (1.15.0); older launchers show the label as it is. The launcher sends `menu <id>` on fd 3 (a parked or `bg` app gets it too: the line
is buffered and a SIGSTOPped app reads it after Back's SIGCONT). While the app is open it may update any
declared item's label live with `menu-label <id> <label>` (1-30 characters, valid line). A bad `menu_item`,
`menu_items` or `menu_more` is a manifest problem (the app is not listed). Older launchers ignore unknown keys.

**An item that sets a number (launcher 1.12.0; CarPlay's volumes, spec 80 §11.6):** `"range": [min, max, step]` in an item of
`menu_items` or `menu_more` (whole numbers, -1000 to 1000, min < max, 1-100 steps). The app says where it stands with
`menu-value <id> <n>` (after `ready`). Picking the item then opens the **adjuster** over the menu (`expect-state
menuedit=<id>`) instead of sending `menu <id>`: the item's live label, a bar with `-` and `+` beside it, OK.

* Jog, or tilt right / up and left / down: one step per click. A tap on `-` or `+`: one step. A finger on the bar: there at once, and
  it follows the finger until that is lifted. Values are min + whole steps; one between two steps goes to the next in the
  direction turned.
* Each new value goes to the app at once as `menu <id> <n>`, so it is heard or seen while one turns. The app answers with
  `menu-label`, and with `menu-value` only if it took another value (an echo of every value would pull the bar back
  while the knob turns). The app saves when it has been quiet for a moment, not at every step.
* Push, OK, BACK, MENU or a tap beside the box: back to the menu, the item still focused. There is no undo.

Only for `resident` apps (a stopped one could not follow). Without `menu-value`, or on an older launcher (which ignores the
key), the item is a plain one: `menu <id>`, so the app keeps an answer for that and declares `"stay": true` too. A bad
`range` is a manifest problem. Tests: `test.sh menu_range`.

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

### 5.4 The grid's app menu: Pin, App info, Wipe data, Uninstall, reorder (launcher 1.10.0, 2026-12-23; reorder 1.22.0)

MENU on a focused app tile opens its menu as the SDK's side menu at the right edge (`expect-state menu=1`; not
on the Settings tile, not while an open or another action is under way). BACK, MENU, LEFT or a tap beside the
menu closes it.

| Item | Does |
|---|---|
| Pin / Unpin (focused; launcher 1.3.0) | writes `pinned` into the app's `app.json`; pinned apps sort first |
| App info | a read-only page (`screen=info`; jog scrolls, BACK returns): id, `app.json` version (not the package's: the card does not record that), medium and folder, size of app and data (counting stops after 150 ms: "more than …"), memory needed and free, `resident`, service state, size and last 8 lines of `stderr.log` (bytes that are not plain ASCII shown as `?`) |
| Wipe data | deletes `<root>/Documents/<id>/`, the app stays. No such folder: toast "<name> has no data" |
| Uninstall | deletes `<root>/g80apps/<id>/`. **The data stays**, as when the desktop installer leaves an app out (spec 70 §6), and is there again if the app is put back |
| Move left / Move right (1.22.0) | swaps the app one slot earlier/later within its pinned/unpinned group, saves `g80apps/.order.json` on the primary apps medium (making it rw briefly, then ro again), keeps the menu open and toasts `"Position X of Y"` (or `"<name> is already first/last"` with no write) |
| Move to front / Move to end (1.22.0) | moves the app to the first/last slot of its pinned/unpinned group, saves `g80apps/.order.json`, closes the menu |
| Sort A-Z (1.22.0, shown when `.order.json` exists) | deletes `g80apps/.order.json` so apps revert to alphabetical order, closes the menu |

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

### 5.5 The side: a parked app runs on beside another one (launcher 1.11.0, 2026-12-23; for CarPlay's route)

Opening an app while a `resident` app is parked no longer ends that one: its record moves from `G.app` to `G.side`
(`expect-state side=<id>`). There it runs on as it does when parked: no window on the screen, no `fg`/`bg`, no keys, no
pings; `lang` and `parked` are passed on; `title`, `menu-label` and `log` from it work, everything else is ignored but `want-fg`.

| When | Then |
|---|---|
| the open app closes | the side app is the parked app again (within one round of the poll loop, not while an open is pending) |
| its tile is tapped, or its service sends `open` | it comes to the front; the open app closes, or takes the side if it is resident |
| it sends `want-fg` | the same, but only over the grid, a parked app, or an app whose own service runs on (a music player); over a game it is logged and dropped |
| a third resident app needs the side | the one that is there is closed |
| card pulled, launcher quit, power off, uninstall, wipe, its crash | as for the open app |

**Memory:** both must fit: less than the new app's `min_free_mb` + 100 MB free = the parked app is ended as before 1.11.0, with the
toast. The car has 2 GB and had 815 to 1448 MB free when an app was opened; the emulator has 1 GB. Each move writes the free memory and
the load average into `launcher.log` (`side: carplay runs on beside the next app (900 MB free, load ...)`).

The Apps icon still opens what was in front last. Tests: `test.sh side`.

### 5.6 Hold MENU: the app switcher (launcher 1.14.0, 2026-12-28; `switcher.c`)

Going from one app to another took MENU, Minimize, turning and a push. Holding **MENU for 0.5 s** shows the apps used last as a row of cards,
with the one before the open app chosen: hold, push = the other app. Jog and LEFT / RIGHT choose, push or a tap opens, BACK,
MENU, the header BACK or a tap beside the cards goes back. Why MENU: docs/33 §9.

* **The first card is "Apps Launcher"** (1.20.0): the grid with all apps. It is always there, also when no app was opened yet. Over an app it does what leaving the app does:
  a `resident` one is parked, any other is closed. From a screen of the car's it brings Apps to the front on the grid.
* **The cards keep their places** (1.20.0): the apps stand in the order in which they were first opened since the launcher started. A newly opened one goes to the right end, nothing
  else moves. Until 1.19 the last used was first, and cards that changed places were confusing.
* **Chosen at first:** the app used before the open one; on the grid or over a screen of the car's the one used last; if there is none, "Apps Launcher".
* **Which apps.** Those that were in front since the launcher started: the last 6, and any older one that still runs. Under the name: its `title`, else "Running"
  (its screen or its service is alive) or "Starts again".
* **While it is up** the open app is hidden as under its app menu (§5.2). Screen `switch`; an app opened by a plugged-in phone still comes to the front.
* **Choosing** is the same as leaving the open app and opening the tile of the other: a `resident` app is parked and may run on at the side (§5.5), any other one is
  closed (`quit`: it saves). Too little memory for the chosen app is said before anything is closed.
* **MENU waits.** The button helper (§12) times the hold, inside Apps, too, and passes a short press on. While it does not run the launcher does it, inside Apps only. To tell a press from a hold, it acts on MENU's **release**: an app gets `key menu press` and `release` together then. Another key pressed
  meanwhile makes it a press at once. Should MENU ever arrive without its releases, the launcher notices at the second press and acts on the press again, without the hold.
* **HOME** or anything else that takes Apps off the screen closes it.

**On the car's own screens**, too: radio, map, home. MENU does not come to the launcher there, so the button helper (§12) holds the car's buttons all the time, not only
while an app plays. Until 1.18 that was a setting, off by default ("Hold Menu for app switch"); it worked well in the car, so since 1.19.0 it is always on and the setting is gone.

* The helper keeps MENU back until it is released (sent on then, 60 ms long) or 0.5 s have passed (`menu hold`; the car sees nothing of that press). It keeps
  the MICOM's "held" pulses of that press back, too: UISM would take them for the last key it saw, and a held BACK is HOME.
* The launcher shows the switcher and asks for the front (`want-fg`). BACK leaves Apps (`back`): the car then shows
  its **home** screen, also when the driver came from the radio (docs/33 §9). If the front does not come within 3 s, the switcher closes.
* In a call (`keys pass 1`), or if the helper or the launcher hangs, MENU is the car's as every other key.

Tests: `test.sh switch_`, `testapps/test_keydev.py`; `tests/emulator_switch.sh` (the real shell, Xorg and UISM). State key: `switch` (the chosen app; `(apps)` = "Apps Launcher").

## 6. Settings state

`/usr_data/g80/state/launcher.json` (atomic write): `focus` = last focused tile id, `seek_to_apps` = "SEEK controls app music" (§12,
default true). Read at start; missing/corrupt = defaults. An older file may have `hold_menu` (before 1.19.0) and `seek_apps` (before 1.21.0): ignored, and gone at the next write.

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
unknown top-level keys); `"keys": ["seek"]` = it takes SEEK while it has the music (§12, launcher 1.13.0; unknown words are ignored);
`null` = no service. Not an object, `exec` missing, outside the folder, not found or not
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
logged, and Settings > Services shows "<name>: stopped after 5 restarts" (warning colour) until the car restarts; the row "Services" in Settings says "1 stopped".
That screen has one row per service: running / starting / restarting / done. When a service ends, its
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
| S→L | `open driver` | the same, because the driver tapped something of this app elsewhere in the car (launcher 1.11.0; only with `G80_AUDIO=1`, older ones do not answer it): whatever app is open makes room |
| L→S | `ok opened` / `ok unparked` / `ok already` | done; `already` = the app was open (Apps in the background: the launcher sends `want-fg` to the shell) |
| L→S | `busy <why>` | not now, dropped and logged: `app <id>` (another app is open and would lose something, see below), `menu` (its app's menu is up), `screen` (Apps is in front on Settings or a dialog), `starting` (an open is under way), `too-soon` (< 2 s since its last `open`), `off` |
| L→S | `refused [gone]` | memory guard (§5 step 1) or the app is not listed any more |
| S→L | `rw` | make my medium writable for a short write |
| L→S | `rw-ok` / `rw-fail <why>` | within 4 s (`timeout`, `read-only`, `gone`); `rw-ok` holds the medium rw (a refcount, §5 step 1a); asked while the medium goes back to ro, it waits for that first (1.17.0) |
| S→L | `ro` | done writing; answered `ro-ok`; the medium returns to ro when nothing else needs it |
| L→S | `rw-revoked` | the rw window is over: 10 s after `rw-ok` without `ro` (not renewed by a second `rw`) |
| both | `audio …` | the car's sound, §11 (launcher 1.11.0) |
| both | `keys …` | the wheel's voice, CALL and END buttons, §12 (launcher 1.13.0) |
| S→L | `log <text>` | a line into `launcher.log` (with any unknown line: ≤ 200 per run, then dropped) |

**`open` and the one-app rule (§5: one app at a time, the owner's screen first).** The launcher never
interrupts what the owner is doing: when another app is open in front or under its menu, when Apps is
in front on Settings or a dialog, or while another open is starting, the request is answered `busy …`, logged
and **dropped** (it does not wait: a service that still wants it asks again later, e.g. at the next plug-in).
Since launcher 1.11.0 two kinds of open apps do not stand in the way: an app that is not resident and whose **own service runs
on** (a music player: it loses only its screen, no toast), and a parked one (it goes to the side, §5.5).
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

## 11. The car's sound (launcher 1.11.0, 2026-12-23; `audio.c`)

Several apps can play through the car's main source for themselves (CarPlay's relay, Surround), speak, or listen. The launcher decides who may;
**it opens no device and sends nothing to the car.** The apps do that with their own helper processes, which run in a session of their own and
give the car's source back when the app dies, also when the launcher dies. An app asks through its service (§10).

The launcher sets **`G80_AUDIO=1`** for every service and app. Without it (an older launcher) an app sends no `audio` line and does as before: old
launchers do not answer unknown lines.

**The rules.** What the driver chose last is heard. Music nobody asked for (`auto`) never takes the sound from an app. Speech and talks make the music
wait, they do not end it. The car itself comes first: an app sees in the car's log that a source was chosen or that the car speaks, and lets go.

| S→L | Meaning |
|---|---|
| `audio want music driver` / `auto` | play for myself: the driver asked for it / it began by itself (a phone after the plug-in, going on after the start) |
| `audio want speech` | a direction or a message: seconds |
| `audio want talk` | Siri, a call, a voice app: speech output **and** microphone, one grant |
| `audio held` | answer to `hold`: only silence leaves me now |
| `audio done music [why]` | I let go of the music, or do not want it any more. Not before it is true |
| `audio done voice [why]` | my channel and microphone are closed. `why`: one word for the log (`car`, `end`, `phone-gone`, `device`) |

| L→S | Meaning |
|---|---|
| `audio yes music` | yours: take the source and play |
| `audio yes speech own` / `other`, `audio yes talk own` / `other` | open the channel. `own`: after closing it **you** send the main source again (the car's, or your own): MICOM does not bring it back by itself. `other`: the app that waits does. May come again with the other word when the music app goes away meanwhile |
| `audio no music busy` / `taken` / `voice` | another app has it / a newer request replaced yours / somebody speaks: ask again in a second if you still want it |
| `audio no speech busy`, `audio no talk busy` | another app speaks |
| `audio hold` | be silent, keep your place and the source, answer `held` |
| `audio go` | the voice is over: send your source again and play on |
| `audio stop music <app>` | the driver chose that app: let go, answer `done music` |

**Promises.** Every `want` gets one `yes` or `no` within 5 s (a request that was withdrawn with `done`: none). `yes music` comes only after the last app's
`done music`, or 1 s after its death; `yes speech|talk` only after `held` or `done music`, or 1 s without an answer; `go` only after `done voice`, or 1 s after the
speaker's death. Nobody is told to start music while a voice is on. **Duties of an app:** hold nothing without a `yes`; ignore `hold`, `go` and `stop` when it
holds nothing (lines can cross); keep reading fd 3 while it waits.

**Limits.** `hold` unanswered for 1 s: taken as held, logged. `stop` unanswered for 3 s: the service is SIGKILLed and restarted as after a crash (§10). A
service that closes its line with the sound in its hands: killed after 1 s. `speech` ends after 90 s, a talk has no limit. After the death of an app that held
something nothing is granted for 1 s, in which its helper cleans up.

| Music slot | FREE | ON | HOLDING (`hold` sent) | HELD | STOPPING (`stop` sent) |
|---|---|---|---|---|---|
| `want music driver`, another app | `yes`; during a voice `no music voice` | `stop` to the holder → STOPPING; the holder speaks just now: `no music voice` | `no music voice` | `no music voice` | waits; the one that waited: `no music taken` |
| `want music auto`, another app | the same | `no music busy` | `no music busy` | `no music busy` | `no music busy` |
| `want music`, the holder | – | `yes` | – (`go` comes) | – (`go` comes) | waits like another app |
| `done music` | – | → FREE | → FREE, voice `yes … own` | → FREE, voice `yes … own` | → FREE; a waiting voice first, then the waiting app |
| another app wants a voice | `yes … own` | `hold` → HOLDING | – | – | waits for `done music` |
| the holder itself wants a voice | – | `yes … own`, stays ON | – | – | waits for `done music` |
| the voice is over | – | – | `go` → ON | `go` → ON | – |

**Log** (`launcher.log`, at most 1000 lines a run): `audio: music surround`, `audio: speech carplay over surround, silent after 430 ms`, `audio: go surround
after 5210 ms`, `audio: surround did not let go in 3 s: killed`. State keys: `music` (`surround:held`), `voice` (`carplay:talk`). Tests: `test.sh audio` (services that say
what the test tells them, `testapps/tsvc_say.py`).

## 12. SEEK and the wheel's other buttons (launcher 1.13.0, 2026-12-27; `keys.c`, `keydev.c`)

**The setting "SEEK controls app music"** (Settings, above "Turn Apps off"; launcher 1.18.0) decides about SEEK alone. **On by default since 1.21.0.** Off is the way out: SEEK is the car's, also
while an app plays, and over an app's music the car seeks its own source. The helper runs in both cases (for MENU, §5.6), and `keys on` is served in both.

* **The saved value is called `seek_to_apps`.** 1.18 to 1.20 saved `seek_apps`, `false` whenever anything was saved, asked for or not: it says nothing about the driver's wish and is ignored.
* **Switched live.** The helper stays. A SEEK press the app was told of still gets its release (`audio key next 0`), also when the helper crashed (then `keys up`, `keys call 0`, `keys end 0`, too).
* **An app's own helper** (CarPlay before 1.12.0) and ours cannot both hold the device: who comes second finds it in use. In a car CarPlay 1.11 never got it, since ours was there first: its held voice button
  was the car's Bluetooth Siri (2026-12-28). If ours comes second it logs `the buttons are in use` and tries again after 2, 10, then every 60 s.

**SEEK means "the next one of what is heard"**, on the wheel and on the panel, whatever is on the screen. What is heard is known here (§11), so
no app reads the button or decides whose it is:

| The car's sound | SEEK |
|---|---|
| an app has the music slot, and its manifest says `"service": {"exec": …, "keys": ["seek"]}` | goes to its service: `audio key next 1`, `audio key next 0` (`prev`): down and up. The car does not see it |
| an app that does not say so has it | the car's |
| nobody: radio, SiriusXM, USB, disc, Bluetooth | the car's: it seeks the station or skips, as ever |

While the music is held for a voice it is still its app's. While one app takes the music from another it is the new one's. A release goes where its press
went. An app acts on `1`, or on the time between the two (winding).

A SEEK that reaches the launcher through UISM and the shell goes the same way (with the setting off: to the open app). When no app has the music, it goes to the open app like any key
(`key seek+ press`): a game may use it. On the car UISM did not deliver it to us (spec 00).

**Why the launcher holds the device.** UISM hears the buttons through Xorg, whatever else reads them: the radio under our music would seek, too, and a new
station is a new source, which ends the app's music. So the press must be kept from UISM (`EVIOCGRAB`), with a uinput stand-in in front of Xorg for all other
keys. Only one process can hold the device, so apps that need another of its buttons ask here as well.

**`keys` lines** (service line, §10; one app at a time; the launcher sets **`G80_KEYS=1`**, older ones do not and do not answer):

| Dir | Line | Meaning |
|---|---|---|
| S→L | `keys on [ms]` | I have a use for the buttons below; a voice press is a hold after `ms` (200 to 900, 500) |
| S→L | `keys voice 0\|1` | the voice button, held, is mine; a short press stays the car's own voice command |
| S→L | `keys siri 0\|1` | I listen: every voice press is mine, from its down edge |
| S→L | `keys call 0\|1` | CALL and END are mine |
| S→L | `keys pass 0\|1` | the car uses its microphone: every key is the car's, SEEK too |
| S→L | `keys off` | give them back |
| L→S | `keys ready` | the buttons are held; again after each `on` |
| L→S | `keys pre`, `hold`, `up`, `tap` | held for 250 ms; it is a hold (down now); released; it was short and went to the car |
| L→S | `keys call 0\|1`, `keys end 0\|1` | CALL, END: down 1, up 0 |
| L→S | `keys lost` | the helper ended: every button is the car's (1.21.0). The app keeps its place and its settings; `keys ready` comes by itself with the next helper |
| L→S | `keys no busy` | another app has them. The wish is dropped; ask again after a while |
| L→S | `keys no device` | only launchers before 1.21.0: they cannot be held here, the wish is dropped |
| L→S | `keys no off`, `keys again` | only launcher 1.18: switched off in Settings / switched on, ask again |

All start at 0. The app repeats its settings about once a second: 6 s without any of them and they are 0 again. `keys on` gets no answer while the buttons are not held: say it again every few
seconds until `keys ready`, and with each new line to a launcher. So it does not matter which of the two starts first, or starts again.

**No screen matters here.** The voice button is the app's while it says `voice 1`: over another app, over the car's own screens, with Apps never opened. The car hears nothing of a hold (not its press, not the MICOM's
"held" pulse), so its own Siri does not open beside the app's.

**The helper**, `g80launcher --keys`: the launcher's own binary as a process of its own, so nothing more is installed. It runs as long as the launcher does,
for MENU (§5.6; before 1.19.0 only while there was a use for it). It must never cost the driver a button:

* It takes the device only when Xorg has the stand-in (asked from Xorg's device list by libXi; only root may look into Xorg's `/proc`) and no
  button is down, and gives it back only when none is (3 s at most).
* Every line from the launcher is a sign of life (at least one in 2 s). After 6 s without one, every key goes to the car.
* Its input closes (the launcher ended or crashed): it gives back and ends. Its own loop hangs: `alarm()` ends it. In every case the kernel frees the
  device and removes the stand-in.
* It ends by itself: logged, `keys lost`, started again after 2, 10, then every 60 s. Until then every button is the car's.
* It runs as the launcher does (`meego`): the factory's udev rules give group `video` the event devices, and `meego` `/dev/uinput`.

Key codes (evdev): panel SEEK 16, 17 and voice 59, 76 seen on the car; wheel SEEK 64, 65, CALL 61, END 62 and MENU 38 follow from the factory's table.

**Log**: `keys: ready`, `keys: carplay wants buttons of its own`, `keys: ended by itself (exit 3): …`, `settings: SEEK controls app music on at the start`. State keys: `keys` (`ready:carplay`), `seekapps`. Tests: `test.sh keys_`
(a stand-in for the helper, `testapps/tkeys.py`; each button's logic with random keys, `testapps/test_keydev.py`); `tests/emulator_keys.sh` (the real
Xorg and UISM).

## 13. The car's Bluetooth (launcher 1.16.0, 2026-12-28; `bt.c`, `btdev.c`)

**An app on the screen can find, pair and connect a Bluetooth device with a serial port** (an OBD dongle, a sensor) and gets a socket that is
the serial line. It needs to know nothing about the module, and it cannot leave the driver without a phone.

The unit has one Bluetooth module with one command line, and the factory phone app lives on it (docs/62). While an app has it **the phone is
paused**: no calls, no Bluetooth music. So:

* Only the app the driver sees can have it. Its manifest says `"bluetooth": true` or `"phone"` (shown in App info), and a service cannot ask.
* The header says "Phone paused" under the clock. A fullscreen app covers the header and has to say it itself.
* HOME, park, close, a crash of the app: given back at once. Under a car pop-up, the app menu or the switcher the app keeps it for 15 s.
* It does not start during a call, and a call that comes in ends it.
* Nobody does anything for 90 s, or for 10 min with a device connected: given back.
* A phone is never listed and never touched, not even by its address. No setting of the module is changed.
* **An app with a counterpart on the phone** (launcher 1.17.0) says `"bluetooth": "phone"` instead of `true`. Then `paired` lists the phones, too, and `serial` and
  `connect` take them: this opens the phone's serial port where the counterpart listens (UUID 0x1101), nothing else of the phone. Never `pair` or `forget` a phone: the
  driver pairs it in the car's own Bluetooth settings. App info says so. An older launcher does not list such an app: it needs `requires_core=1.17.0`.

**`bt` lines** (app line, §5; the launcher sets **`G80_BT=1`** for apps, older ones do not and do not answer). `<addr>` is 12 hex digits, `<class>` the
class of device in hex:

| Dir | Line | Meaning |
|---|---|---|
| A→L | `bt on` | I want it. Answer: `bt ready` or `bt no <why>` |
| A→L | `bt off` | I am done. Answer: `bt gone off` |
| A→L | `bt search [s]` | look around for 5 to 60 s (20): `bt found <addr> <class> <name>` for each, then `done`, which may be up to 40 s after that time (the module asks for the names last; 1.18.1, before it was cut off after 4 s). To go on looking, ask again: a new search forgets what the last one found, so `pair` may say `unknown` for a while |
| A→L | `bt paired` | what the car knows, without phones (with them for `"phone"`): `bt device <addr> <class> <name>` each, then `done paired ok <places in use, phones too>` (of 5) |
| A→L | `bt pair <addr> <pin>\|auto` | `auto` tries 1234, then 0000. `bt code <6 digits>` when the device shows a code to compare |
| A→L | `bt serial <addr>` | has this paired device a serial port? `ok` or `none` |
| A→L | `bt connect <addr>` | `bt done connect ok <path>`: connect to this unix socket; its bytes are the device's |
| A→L | `bt disconnect`, `bt forget <addr>`, `bt cancel` | end the link; delete the pairing; stop what is running |
| L→A | `bt done <command> ok\|<why> [more]` | exactly one for each command |
| L→A | `bt lost` | the device is gone; the module is still yours |
| L→A | `bt gone <why>` | it is over: `off`, `screen`, `call`, `idle`, `launcher`, `error` |
| L→A | `bt log <text>` | every line to and from the module (1.19.1; before, a few), without names, numbers, PINs and the second half of addresses, for the app's own log |

`no`: `manifest`, `screen` (not in front), `call`, `phone` (the car's phone app is not up yet), `module` (silent), `device` (cannot be had here).
`done`: `busy` (another command runs), `off` (you do not have it), `bad` (not a command I understand), `failed`, `canceled`, `unknown` (not paired), `full` (all five
places taken), `pin` (wrong), `none`, `refused <n>` (the module's error number; also of `search`, `pair` and `serial` since 1.19.1), `timeout` (also: the device does not answer a pairing).

**Pairing beside a phone (1.21.1).** While a phone is connected the module rejects every other device, says `OK` to us and then nothing (docs/62 §1a; seen on a car). So `pair` answers
`refused 1011` at once then, without trying, also before `unknown`. What an app does: ask the driver to turn off the phone's Bluetooth, **give the module back (`bt off`) meanwhile, so that the
phone app sees the phone go**, and ask again every few seconds. A device that does not answer is called twice, then `timeout`; this takes as long as the module tries, not 35 s
each time. An app that leaves in the middle of a pairing: the module's question for a PIN is answered with no.

**Busy and refused (1.19.1).** The module does nothing new while it connects something, as it does by itself after the car has started: the launcher asks again for 15 s, then
says `refused 1004`; the app can ask again. `refused 1011`: a phone is connected, and the module connects and pairs no second device; only the driver can change that
(the phone's Bluetooth off). A search finds 20 devices at most.

The link and the socket live and die together: close the socket and the device is disconnected; the device goes and the socket ends.
In C: `g80_bt_there`, `g80_bt`, `on_bt`, `g80_bt_open` (spec 20 §5); `sdk/c/tests/t_bt.c` is a whole example.

**The helper**, `g80launcher --bt`: one process for each `bt on`, the launcher's own binary. The phone app must go on, as the same process, however
this one ends:

* It holds every thread of the phone app with `ptrace` and lets go without a signal. SIGSTOP would do for the holding, but the phone app takes the
  SIGCONT after it for a crash and starts again (docs/62 §3). When the helper dies, the kernel lets go.
* No line from the launcher for 6 s (it sends one every 2 s), or its input closes: it gives back and ends. Its own loop hangs: `alarm()` ends it.
* `quit` not done in 4 s: the launcher kills it. A phone app that is found stopped after that is woken with SIGCONT, the last resort.

**Log**: `bt: tbt wants the car's Bluetooth`, `bt: ready`, `bt: the phone app goes on (screen)`. State key: `bt` (`off`, `starting`, `ready`, `ending`).
Tests: `test.sh bt_`; `testapps/test_btdev.py` (the helper against a stand-in module, `emulator/bt_sim.py`); `tests/emulator_bt.sh` (the unit's real phone
app). On the Mac the helper holds with SIGSTOP, so **only the emulator tests the ptrace part**: run it after a change to `btdev.c`.

**Not known yet** (needs a car): how fast the link is, what the phone app makes of a phone
that came or went while it was paused (the helper logs how many such lines there were), and whether another factory program waits for it.

## 14. Stereo music and the Surround Sound screen (system 1.23.0, 2026-12-31; `core/sound/`, `core/settings/`)

The driver chooses in the car's own Settings > Sound > Premium Sound > Surround Sound how stereo is played. `core/settings/SurroundPane.qml` is the right side of that
screen (docs/63 section 6); **`/usr_data/g80/launcher/g80-sound`** is the player that does it. The launcher itself takes no part and has no line for it.

| Entry | `choice` | What the amplifier gets |
|---|---|---|
| Car Surround | the car's switch is on | stereo PCM, the switch on |
| All Speakers | `all`, nothing kept, anything unknown | stereo PCM, the switch off |
| Front Stage | `front` | AC-3 5.1: left and right in front, the rest silent |
| Light Room | `dry` | AC-3 5.1: center -9 dB, rear -14 dB |
| Studio 5.1 | `house` | AC-3 5.1: center -12 dB, rear -6 dB, the middle of commercial 5.1 albums |

**For an app.** Where it would run `aplay -q -D hw:0,1 -t raw -f S16_LE -r 48000 -c 2`, it runs `g80-sound -D hw:0,1` if that file is there and executable, else `aplay`:

    g=/usr_data/g80/launcher/g80-sound; [ -x $g ] && exec $g -D hw:0,1; exec aplay ...

Same input (stereo, S16_LE, 48 kHz, on stdin), it ends when the input ends, and it ends with aplay's exit code when the device cannot be opened. Section 11 is unchanged: nobody plays
without `audio yes music`, and g80-sound asks nobody. Only for music that is stereo and has no picture: 5.1 files go to the device as they are, and the sound comes about 0.2 s later than with aplay (calculated from the blocks and pipes).
Mix spoken words in **before** it: nothing can be added to the 5.1 stream after it.

**The choice** is in two databases that only the Settings app writes and g80-sound only reads (looked at three times a second): the car's switch, `mSoundSurround` in
`/app/data/app_settings/SettingsScreenSettings.db`, and the entry, table `c` key `choice` in `/home/meego/.local/share/data/QML/OfflineStorage/Databases/<md5 of "g80sound">.sqlite`.
The switch on always means Car Surround; the entry stays kept, so a push on the picture, and the car's line on the left, go back and forth between Car Surround and the last of the others. A change among the last three is a crossfade of 21 ms; between stereo and 5.1 the player is started again (the amplifier has to lock again: how long that is
silent only the car can tell).

**When something is missing** the music goes on as plain stereo: no sqlite, no database, an unknown entry; the unit's encoder (`ffenc_ac3` in GStreamer) cannot start, ends, or writes
something else (at once), or gives nothing for 6 s. A failed encoder is not tried again until the unit starts again (`/tmp/g80-sound.noenc`). Not covered: a processor too slow for it would be heard as gaps.

Its children are killed when it is killed, so the device is free at once. Tests: `core/sound/test.sh` (host), `tests/emulator_e2e.sh E12`.
