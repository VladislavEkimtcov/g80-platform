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
apps/launcher/ui.c           header, grid, settings screen, confirm dialog, toasts (cairo)
apps/launcher/win.h + win_x11.c + win_headless.c   window/surface backend (X target, image host)
apps/launcher/build.sh       target -> apps/build/launcher/g80launcher
apps/launcher/test.sh        host tests (§8)
apps/launcher/testapps/      tiny host test apps speaking g80app/1 (built with the SDK host lib)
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
`env` ≤ 16 string pairs (names `[A-Z0-9_]+`, not `G80_*`, `DISPLAY`, `LD_*`). Invalid manifest = app skipped +
a problem line ("<folder>: <reason>"). Rescan on every shell `fg` (cheap: ≤ 64 folders, file ≤ 64 KB).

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
   and every closing child from it, grid, toast "Apps card removed". When the SD card had a running app, its
   mount cannot go (the kernel refused while the app held it, and meego may run `/bin/mount` but not
   `/bin/umount`): the toast is "Card removed. Restart the car to use it." (docs/37 H2).
   When an app's process is reaped, its process group is SIGKILLed too: a helper it forked must not keep the
   medium busy (docs/37 H5). Shell `ev 801` / `ev 3211` (power off): settings saved, the app closed
   (quit, SIGTERM after 1 s, SIGKILL after 2 s), so the medium goes back to read-only (docs/37 M8).
4. Send `hello g80app/1 <lang> 1280 627` (`fullscreen`: `1280 720`). Map the window when `ready` arrives or after 3 s.
Lines L→A: `hello …`, `fg`, `bg`, `key <name> <status> [n]`, `lang <code>`, `ping <n>`, `quit`, `menu <id>` (§5.2,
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
| `menu_item` label (only when declared; launcher 1.5.0) | `menu <id>` to the app, then as Back to <name> (map + `fg`) |
| `close_label`, or "Close <name>" | close (quit → TERM after 2 s → KILL after 4 s), grid |

**The app's own item (launcher 1.5.0, 2026-12-12; CarPlay's "Clear navi arrow", spec 80 §5):** `app.json`
`"menu_item": {"id": "<id>", "label": "<label>"}`, id as an app id (`[a-z0-9_-]{1,32}`), label 1-30 characters.
One item at most: the box holds four rows (Back, Minimize, the item, Close). The launcher sends `menu <id>` on
fd 3 (a parked or `bg` app gets it too: the line is buffered and a SIGSTOPped app reads it after Back's
SIGCONT), then goes back to the app; it does not wait for an answer. A bad `menu_item` is a manifest problem
(the app is not listed). Older launchers ignore the key (unknown keys are ignored), so the item just does not
show.

Jog / tilts up-down move the focus, push activates. While the menu shows, shell `bg`/`fg` are not passed on
(the app already has `bg`; `fg` comes with Back) and `want-fg` from the app does not leave the menu. The app
exiting or the card being pulled closes it as usual (grid). A launcher older than 1.4.0 ignores both keys: the
app runs at 1280x627 under the header and gets MENU itself.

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
  `poll-mounts`, `expect-state` keys `media`, `refs:<medium>`, `rw:<medium>`, `pending`, `expect-trace`,
  `expect-not`, `mark`, `expect-state k=v`, `check <cmd>`, `sleep <ms>`; trace in `<dir>/trace.txt`.
* Test apps: `apps/launcher/testapps/tapp.c` speaks `g80app/1` raw (no SDK) so it can misbehave on purpose;
  the SDK `demo` is hosted in one case.
* No PNG assets: built-in glyphs (first letter, gear). Launcher texts are English only.
