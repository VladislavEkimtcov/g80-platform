# Spec 10: the AppXMData shell (`apps/shell/`)

Owner: shell agent. Read `00_common.md` and `apps/STATUS.md` (M0 table) first. Target size ≤ 1,500 lines of C
plus tests. This binary replaces the factory `/app/bin/AppXMData` on the root filesystem. **It is the only
thing that can stop the head unit from finishing its boot** (M0 a: if app 25 dies or never registers, UISM
never launches Settings, so no card can repair the unit). Correctness and "never exit, never block" beat every
other goal.

## 1. Files

```
apps/shell/shell_core.[ch]     pure state machine (no I/O, no libdbus, no X): all decisions
apps/shell/shell_main.c        I/O glue: poll loop, D-Bus (libdbus), X (dlopen), process spawn, files
core/shell/shell_bitmaps.h     generated, checked in: 1-bit text bitmaps (§6)
core/shell/tools/mkbitmaps.c   host tool (cairo + Noto Sans, third_party/fonts) that writes shell_bitmaps.h
apps/shell/test_core.c         host unit tests of shell_core (scenarios §9)
apps/shell/build.sh            target build -> apps/build/shell/AppXMData (+ NEEDED check §8)
apps/shell/test.sh             host tests (build test_core with hcc, run it)
```

## 2. Start-up, in this order

`main(argc, argv)`:

0. `--selftest`: print the libdbus version and the result of `dlopen("libX11.so.6")`; then, only when
   libX11 loads and every X symbol the shell uses resolves, `g80shell <VERSION> selftest ok` and exit 0;
   otherwise `g80shell <VERSION> selftest FAILED` and exit 1 (a shell that could never draw is not
   installed; docs/37 M1). `--version`: print the version. The installer runs
   `--selftest` on the unit before it swaps the file in (spec 60), which proves the dynamic linking works.
1. **Kill switch, before D-Bus and X** (no allocation beyond the stack, no libdbus call):
   * if `/usr_data/g80/disabled.auto` exists: rename it to `disabled.auto.last` (record only; not a switch).
   * if `/usr_data/g80/disabled` exists, or `/usr_data/g80/disabled.once` exists (unlink it first), or
     `/navi/g80cp_off` exists, or any `/media/<x>/g80cp_off` or `/media/<x>/<y>/g80cp_off` exists (the factory
     automounter mounts a USB stick at `/media/front_usb/<volume label>/`, docs/06; symlinks below `/media`
     are not followed):
     `execv("/app/g80cp/backup/_app_bin_AppXMData", argv)` with the same `argv`/`environ`, after setting
     `FD_CLOEXEC` on every fd ≥ 3. If the backup is missing or the exec fails: log it and continue as the
     shell (step 2): a shell that answers UISM is always better than nothing.
2. **D-Bus, target < 50 ms after exec.** `dbus_bus_get_private(DBUS_BUS_SESSION)`; on failure retry every
   500 ms forever (log once per 30 s). `dbus_connection_set_exit_on_disconnect(conn, FALSE)`.
   * `dbus_bus_request_name("com.lge.car.afw.app25", DBUS_NAME_FLAG_DO_NOT_QUEUE)`; if not primary owner,
     retry every 1 s (log), keep everything else running.
   * export object path **`/event`** (`dbus_connection_register_object_path`), interface
     `com.lge.car.afw.iface`: method `ReceiveEvent` signature `(iiiiay)i`, method `Registered` signature
     `ii`, plus `org.freedesktop.DBus.Introspectable.Introspect` returning a small static XML. Reply with an
     empty method return unless `dbus_message_get_no_reply()`. Unknown methods: error reply.
   * `dbus_bus_add_match(conn, "type='signal',sender='com.lge.car.afw.app1',path='/event',interface='com.lge.car.afw.iface',member='BroadcastEvent'", NULL)`
     and handle `BroadcastEvent` `(iiiiay)i` through a filter (`dbus_connection_add_filter`).
   * call `Registered(int32 1, int32 25)` on `com.lge.car.afw.app1` `/event` `com.lge.car.afw.iface`,
     `dbus_message_set_no_reply(TRUE)`. This is the "Register XMDATA" UISM waits for. Log the elapsed ms.
3. **X, after registering.** `dlopen("libX11.so.6", RTLD_NOW)`, resolve only the functions you use
   (XOpenDisplay, XCreateSimpleWindow, XMapRaised, XRaiseWindow, XUnmapWindow, XStoreName, XSetClassHint,
   XAllocClassHint, XSelectInput, XPending, XNextEvent, XFlush, XConnectionNumber, XCreateBitmapFromData,
   XCreateGC, XCopyPlane, XSetForeground, XSetBackground, XFillRectangle, XFreePixmap, XSetErrorHandler,
   XSetIOErrorHandler, XFree, XSync). `XSetIOErrorHandler` must not let Xlib `exit()` the process: the handler
   `longjmp`s back to the loop (or `_exit` is replaced by marking X dead) and the shell continues without X,
   retrying `XOpenDisplay` every 5 s. Display = `$DISPLAY` or `:0`. `XOpenDisplay` itself runs with the guard
   armed (its own round trips: setup, RESOURCE_MANAGER, XKB); the handler's no-guard path is unreachable
   (ultrareview 2026-11-30: it used to `pause()` forever when X died inside `XOpenDisplay`).
   * Toplevel: 1280x720 at 0,0, border 0, background pixel `#06101a`, `WM_NAME` and `WM_CLASS`
     (`AppXMData`, `AppXMData`), events `ExposureMask | StructureNotifyMask`. **Not mapped** until FG.
4. Spawn the launcher (§5). Then enter the loop (§4).

Language at start: argv `-l:<n>` (UISM passes e.g. `-l:7`); LANGUAGE_T: 1 EN, 6 EN_GB, 7 EN_US → `en`;
12 RU → `ru`; 8 FR, 21 FR_NA → `fr`; 11 ES, 22 ES_NA → `es`; anything else → `en`.

## 3. UISM events (wire facts: `00_common.md`, `STATUS.md`)

An event is `(int32 id, int32 src, int32 tgt, int32 cmd, bytes payload)` + `int32 display`. Ignore events
whose `tgt` is neither 25 nor 1024. Read `keyStatus` / entry / language from payload offset 20 (little-endian
int32) only when `len >= 24`.

| Event | Action |
|---|---|
| 2 `EVT_REQUEST_FG` | `XMapRaised` + `XRaiseWindow` + `XFlush`; `fg = 1`. If the launcher is ready: send `fg`, start a 250 ms timer, send the response on `drawn` or at the timer. Else draw the status bitmap and respond at once. Response = event `(3, 25, 1, 1, empty)` on display 1 (`EVT_RESPONSE_FG`, command 1 = `APP_BLENDING_OFF`, like the factory). Never send two responses for one request |
| 129 `EVT_REQUEST_PRE_FG` | log only |
| 1 `EVT_REQUEST_BG` | `XUnmapWindow` + `XFlush`, `fg = 0`, send `bg` (no response to UISM) |
| keys (table in `00_common.md`) | if launcher ready: forward `key …`. Else: `back` + `press` → send `EVT_KEY_SOFT_BACK` `(60, 25, 0, -1, empty)` on display 1 (M0: this is how factory apps leave; UISM answers with BG) |
| 8 `EVT_LANGUAGE_CHANGED` | map languageId @20, send `lang <code>` |
| 510 `EVT_REQUEST_APP_EXIT` | send `quit`; after 2 s (timer) SIGKILL the launcher's process group; then `exit(0)` |
| 9 `EVT_SHOW_POPUP`, 10 `EVT_HIDE_POPUP` (shell 1.2.0) | the car's own pop-ups: §3.1 |
| anything else targeted at 25 | forward `ev <id> <src> <cmd> <hex of payload, max 256 bytes>` |
| broadcasts (tgt 1024) | do not forward (spam: 9109, 9114, 504, …), log at most one line per id per minute |
| broadcasts 801 `EVT_POWER_STATE_NORMAL_OFF`, 3211 `EVT_POWER_STATE_LOGIC_OFF` (ACC off) | the only broadcasts forwarded, as `ev <id> <src> <cmd> -`: the launcher closes its app so the card is read-only again before the power goes (docs/37 M8; launchers before 1.3.2 ignore the line) |
| broadcasts 600 `EVT_DRS_SHOW`, 601 `EVT_DRS_HIDE` (Park interlock, shell 1.1.0) | update the shell's Park state (`600` -> `0`, `601` -> `1`) and send `parked <0|1>` to the launcher |

### 3.1 The car's pop-ups (shell 1.2.0, launcher 1.9.2, 2026-12-22)

UISM draws none of its pop-ups ("update?", Navigation unavailable, low battery, Bluelink call ...): it sends each
one to the app in front, which draws it and answers. Before 1.2.0 they were lost while Apps was in front.

`EVT_SHOW_POPUP` = `(9, 1, 25, -1, POPUP_SHOW_T)`, 9,620 bytes, all fields int32 LE, texts `wchar_t[]` = UTF-32LE,
already in the car's language. The installed firmware's struct is one field longer than its source header:

| Offset | Field |
|---|---|
| 0 | type: 0 none, 1 message box, 2 and 5 text, 3 custom text, 4 progress (the factory plugin does not draw it), 6 list, 7 toast, 8 SiriusXM alert, 9 navigation text, 10 text + checkbox, 11 text + image, 12 animated toast |
| 4 | union, 9,584 bytes (below, offsets from its own start) |
| 9596 | timeout in ms, 0 = none |
| 9600 | ignoreautoclose (byte): an answer or the timeout does not close it |
| 9608, 9612 | popup_type (which pop-up it is, e.g. 41 = "update?", 26 = Navigation unavailable), responsesource: both go back in the answer |
| 9616 | priority: 0 = a touch beside it closes it. Not in structs of 9,616 bytes |

Union: types 2, 5, 9, 10, 11: title[65] 0, text[513] 0x104, button count 0x908 (≤ 4), button types 0x90c, button
texts [4][65] 0x91c; type 10 also checkbox text[65] 0xd2c, checked 0xe40. Types 7, 12: text 0. Type 1: text 4.
Type 6: title 0, items[2052] 0x104 (split by `|`), buttons 0x2114 / 0x2118 / 0x2128. Type 3: title 0, line count
0x104, lines of 2,064 bytes from 0x108, buttons 0x2148 / 0x214c / 0x215c. Type 8: head 0, text 0x104, date 0x908,
button texts 0xa14, 0xb18. Button types: 0 OK, 1 Cancel, 2 icon, 3 text, 4 text greyed out.

Answer: `EVT_POPUP_RESPONSE` `(128, 25, 1, 0, 28 bytes)` = type, button, -1, value, popup_type, responsesource, 0.
Button: 0 none, 1 timeout, 2 ... 5 = the first ... fourth button, 9 = touch beside it; value = the checkbox. When a
pop-up with another popup_type comes while one is up: first `(128, 25, 1, cmd 1, 28 bytes)`, all 0 but popup_type
and responsesource of the old one. Both forms are byte for byte what the factory Home app sends (captured in the
emulator); a pop-up that is never answered keeps UISM from showing the same one again ("SAME POPUP").

The shell keeps the raw struct (it reads only type, ignoreautoclose, popup_type, responsesource) and passes it to
the launcher, which reads and draws it (spec 30 §5.3); a launcher that starts late or again gets it after `ready`.
It ends: by an answer; by event 10 (`popup-hide`; UISM closes it itself on BACK, and on HOME before its BG); by BG
with it still up (answer button 0, `bg` before `popup-hide`); by FG, type 0, or the name lost (no answer).
An answer with an old number is dropped. The texts are never logged.

Sending to UISM: method call `ReceiveEvent((iiiiay) ev, int32 display)` to `com.lge.car.afw.app1`
`/event`, `dbus_message_set_no_reply(TRUE)`. Payload `ay` built with `DBUS_TYPE_ARRAY` of `DBUS_TYPE_BYTE`
(empty array when no payload).

## 4. Main loop

One `poll()` over: the D-Bus connection (use `dbus_connection_set_watch_functions` +
`dbus_connection_set_timeout_functions`, keep a small array of watches; after handling, dispatch while
`DBUS_DISPATCH_DATA_REMAINS`), the X connection fd, the launcher socket, a self-pipe for SIGCHLD/SIGTERM.
Timers: small fixed array, monotonic clock via `syscall(SYS_clock_gettime, CLOCK_MONOTONIC, …)` (avoids
a `librt` dependency). `SIGPIPE` ignored. `SIGTERM` = same as event 510. No call may block: socket writes
are non-blocking with a bounded out-buffer (64 KB; overflow = launcher is stuck → treat as hang §5).

## 5. Launcher supervision

* Spawn: `socketpair(AF_UNIX, SOCK_STREAM)`, `fork()`; child: `setpgid(0, 0)`, `dup2(sock, 3)`, close all
  other fds ≥ 3, stdin `/dev/null`, stdout/stderr → `/usr_data/g80/log/launcher.err` (`O_TRUNC` on each
  spawn; `/dev/null` if that fails), env adds `G80_SHELL_FD=3`, `G80_SHELL_WID=<toplevel id, decimal>`,
  `G80_LANG=<code>` (keep `DISPLAY`, `DBUS_SESSION_BUS_ADDRESS`, `HOME`, `PATH`), then
  `execv("/usr_data/g80/launcher/g80launcher", {"g80launcher", NULL})`; `_exit(127)` if it fails.
  If X is not up yet, `G80_SHELL_WID=0` (the launcher then waits for a `wid <id>` line, §7).
* Children are reaped only with `waitpid(-1, …, WNOHANG)` after SIGCHLD. Never a blocking wait.
* Death (exit, signal, exec failure, ping timeout, out-buffer overflow): log the reason, close the socket,
  kill the process group (SIGKILL), show the status bitmap if `fg`. Restart after 1 s, 5 s, 30 s for the
  1st, 2nd, 3rd death; the counter resets after 5 min of launcher uptime. **3 deaths within 60 s**: write
  `/usr_data/g80/disabled.auto` (atomic: `<unix time> <reason>`), stop restarting for this boot, show the
  "Apps is not available" bitmap on FG, keep answering UISM (FG response, BACK → SOFT_BACK). (Differs from
  gopro.md §4.1 step 4: no exec of the factory app mid-session; staying registered is the proven-safe state.)
* Liveness: send `ping <n>` every 10 s while the launcher is ready; it must answer `pong <n>`. Three missed
  pongs in a row = hang = death.
* Ready deadline: a launcher that has a window (spawned with a wid, or sent `wid <id>` later) must send
  `ready` within 20 s, or it is a death ("not ready within 20 s"), counted like any other. A launcher that
  hangs at every start is therefore auto-disabled (deaths at 20, 41, 66 s). Measured: ready 86-357 ms after
  spawn in the emulator. Without a window there is no deadline (it cannot draw). Timer slot: `SH_T_PING`.

## 6. Status bitmaps

Three 1-bit bitmaps generated on the host by `tools/mkbitmaps.c` (cairo image surface A1 or A8 thresholded, font
Noto Sans Bold 44 px for the first line and Noto Sans Regular 30 px for the second, from
`third_party/fonts/noto-sans` (OFL; shell 1.0.3 on; earlier builds used the unit's own HDB/HDR.ttf)),
stored as XBM-style byte arrays in `shell_bitmaps.h` with width/height:
* `starting`: "Apps" / "Starting - one moment"
* `unavailable`: "Apps is not available" / "Press BACK. Restart the car to try again."
* `off`: "Apps is turned off" / "Remove the card and restart the car."
Draw on Expose (and when the state changes while mapped): fill the window with the background colour,
`XCopyPlane` the bitmap centred, foreground white. Nothing else is ever drawn by the shell.

## 7. Shell protocol `g80shell/1` (launcher socket, one `\n`-terminated UTF-8 line per message, ≤ 4096 bytes;
a longer line is discarded up to the next `\n` and logged)

| Dir | Line | Meaning |
|---|---|---|
| S→L | `hello g80shell/1 wid=<id> lang=<code> fg=<0|1>` | first line after spawn |
| S→L | `wid <id>` | the toplevel exists now (only if `hello` had `wid=0`) |
| S→L | `fg` / `bg` | UISM foreground / background |
| S→L | `key <name> <status> [<N>]` | `00_common.md` key table |
| S→L | `lang <code>` | language changed |
| S→L | `parked <0|1|?>` | vehicle Park state (shell 1.1.0): `1` = in P, `0` = not in P, `?` = unknown. Sent on launcher `ready` and on change from MICOM `LgeDBus_AskSysLastStatus` (byte 2 bit `0x08`, async after `Registered`), `LgeDBus_EventCarIFStatus` (mode 3), or UISH `EVT_DRS_SHOW` (600) / `EVT_DRS_HIDE` (601) |
| S→L | `ev <id> <src> <cmd> <hex>` | other UISM events for app 25 |
| S→L | `popup <seq> <words>` | one of the car's pop-ups follows (§3.1): number, count of int32 words (shell 1.2.0) |
| S→L | `popup-data <seq> <w> <w> …` | its next words in hex, `z<N>` = N words 0; as many lines as needed |
| S→L | `popup-show <seq>` | complete: show it (instead of the one that is up, if any) |
| S→L | `popup-hide` | take it away, no answer |
| S→L | `ping <n>` | liveness, answer `pong <n>` within 30 s |
| S→L | `quit` | save and exit within 2 s |
| L→S | `ready` | launcher window exists; until then keys are handled by the shell |
| L→S | `drawn` | first frame after `fg` is on screen (shell sends `EVT_RESPONSE_FG`) |
| L→S | `back` | leave Apps: shell sends `EVT_KEY_SOFT_BACK` to UISM |
| L→S | `home` | go to the car's home screen (shell 1.3.0): shell sends `EVT_KEY_SOFT_HOME` (61) to UISM; state stays foreground until UISM sends `EVT_REQUEST_BG` |
| L→S | `want-fg` | shell sends event 136 `(136, 25, 1, -1, 20 zero bytes)` (M0 d: UISM then sends FG) |
| L→S | `popup-answer <seq> <button> <value>` | the person's choice (§3.1): button 0-9, value 0/1 |
| L→S | `pong <n>` | liveness |
| L→S | `log <text>` | one line into the shell log |
| L→S | `off` | the user turned Apps off in the launcher (it wrote `/usr_data/g80/disabled` itself): shell sends `quit`, shows the `off` bitmap |

## 8. Runtime kill switch, logging, build

* For the first 180 s after start, every 2 s: check `/navi/g80cp_off`, `/media/*/g80cp_off` and `/media/*/*/g80cp_off`
  (one `stat` each; `getdents64` on `/media` and its subfolders). Found → write `/usr_data/g80/disabled.once` (atomic), log, send `quit` to the
  launcher (SIGKILL the group after 2 s), show the `off` bitmap on FG. Car facts: the SD card is mounted after
  boot, so the start-up check alone would miss a card inserted before ignition.
* Log: `/usr_data/g80/log/shell.log`, rotate to `shell.log.1` at 1 MB, `O_APPEND`, one line per event with
  a monotonic ms timestamp and the wall clock at start. Create the directory if missing. A failing log never
  fails anything. Use `apps/sdk/g80_log.[ch]` if it is there when you start; otherwise write a tiny local
  equivalent in `shell_main.c` (the SDK one may not be ready yet).
* `build.sh`: `xcc` all sources, `xlink apps/build/shell/AppXMData … -- dbus dl`, then check
  `llvm-readelf -d`: **NEEDED must be exactly `libc.so.6`, `libdbus-1.so.3`, `libdl.so.2`** (fail otherwise).
  Print the sha256 of the result.

## 9. Tests (`test.sh`, host)

`shell_core` is driven through an action interface (struct of function pointers: `send_uism`,
`x_map`, `x_unmap`, `x_draw_status`, `launcher_send`, `launcher_spawn`, `launcher_kill`, `write_file`,
`timer_set`, `now_ms`, `log`). Scenarios, each with expected action traces:
1. boot: register sent first; launcher spawned; `hello` sent; `ready` → keys forwarded.
2. FG with ready launcher: map, `fg`, `drawn` → exactly one RESPONSE_FG (3, cmd 1); FG with no `drawn` →
   response at 250 ms; FG with launcher dead → map + status bitmap + immediate response.
3. BG: unmap + `bg`. BACK with launcher not ready → SOFT_BACK (60, tgt 0). `back` line → SOFT_BACK.
4. 3 deaths in 60 s → `disabled.auto` written, no 4th spawn, FG still answered; deaths 61 s apart keep
   restarting with 1/5/30 s back-off; uptime 5 min resets.
5. ping: 3 missed pongs → kill + restart.
6. runtime marker at 30 s → `disabled.once` written, `quit`, kill after 2 s, `off` bitmap; marker at 200 s →
   ignored.
7. language: argv `-l:12` → `ru`; event 8 with 22 → `lang es`.
8. APP_EXIT → `quit`, kill after 2 s, exit requested.
9. malformed input: short payloads (no keyStatus), unknown key ids, 10 KB line, unknown launcher lines,
   `drawn` without FG — no crash, no response duplicates.
10. key mapping table: every id in `00_common.md` → expected line, encoder N from the command field.
11. pop-ups: the words of a captured one, the captured answers byte for byte, replaced, closed by the car, BG, FG,
   late launcher, ignoreautoclose, short / long / garbage structs, bad and stale answers.
Also a host check of the kill-switch path logic (pure function `kill_switch_decide(exists_fn)`).
Build the tests with `hcc` (ASan/UBSan). `test.sh` also runs `build.sh` and fails if the NEEDED check fails.

## 10. Amendments (2026-11-30, from the emulator; sent to the shell agent)

* **Relaunch via 3225.** The factory app answers SIGTERM by releasing its bus name and sending
  `EVT_REQUEST_ABNORMAL_TERMINATION` (3225, 25 → 1) before it exits; UISM then re-executes
  `/app/bin/AppXMData` at once (`OnHandleAbnormalTermination`, "Launch XMDATA"). SIGKILL or a plain exit: no
  relaunch. The shell does the same on SIGTERM (not on 510): `quit` to the launcher, SIGKILL its group within
  2 s, release `app25`, send 3225, flush, exit 0. Never send 3225 otherwise. This is the installer's live swap.
* **Name gating.** Spawn the launcher and call `Registered(1, 25)` only as primary owner of `app25`; on
  `NameLost` kill the launcher group, unmap, retry the name every 1 s.
