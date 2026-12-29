# 33 — CarPlay card: persistence and hard-key handling (normal use)

Status: built 2026-11-28 for the road trip, revised 2026-11-29 after it (section 6); host-tested (`tools/excursion15/test_x15.py`, section
`persist`) and emulator-tested (`tools/excursion15/emulator_e2e.sh`, scenario E12, instance 6).
Code: `tools/excursion15/` (`AppUpgrade`, `x15_keys.py`, `x15_view.py`, `x15_common.py`,
`config.txt`).

## 1. What the card does now

* **No menu.** `MODE=normal` is the default: insert the card, press Update, CarPlay starts. The test code is
  untouched; `MODE=ask` or `MODE=trial` in `g80x15/config.txt` brings it back.
* **No bottom strip** (since 2026-11-29, `NORMAL_STRIP=0`): the picture gets all 1280x720, the launch
  stages ("Waiting for the iPhone", "Connected - waiting for the picture", ...) show in the middle of the
  screen until the picture covers them. No "last picture n s ago" timer any more. `NORMAL_STRIP=1` brings
  the old strip with the red EXIT back.
* **Persistence** (`PERSIST=1`, normal use only). Unplugging the iPhone (or the red **EXIT** with
  `NORMAL_STRIP=1`) is what ends the session for good. Everything else only **minimizes**: the decoder
  stops (no video processing; the FIFO is drained so the receiver never blocks), the pointer grab is let
  go, the window is **destroyed** (not only hidden, see section 6.1), the key grabs are let go. The iPhone
  link (receiver, cpstream, role switch) stays up.
* **Resume = press Update again.** The second run of `AppUpgrade` sees `$T/persist_alive` + a live pid in
  `/tmp/g80x15.pid`, writes `active` to `$T/ui_mode` and ends at once. The viewer builds a **new** window, whose map restarts
  the decoder (FIFO drained, key frame asked for). Any number of cycles.
* **Involuntary ends are not persistent**: unplugging the phone, link lost 6 s, phone silent 25 s, the
  phone's own TEARDOWN, the ignition. The run ends; Update starts a fresh one.
* **No logging and no report in normal use.** `X15_LOG_UNTIL=1` (window already over), no saved stream
  bytes (`X15_NATIVE_SAVE_KB=0`, the Python stream path included), no screenshots. Since 2026-11-29
  (`NORMAL_REPORT=0`) there are also no start-up snapshots (system, dmesg, window list, previous boots), no
  `touch.txt` line per touch, no decoder output files, and the RAM working folder `/tmp/g80probe/...` is
  deleted when the run ends: it was lost at power-off anyway and nobody can read it in the car.
  `NORMAL_REPORT=1` keeps it (diagnosis; the e2e scenarios E10/E12 use it to check the run).
* **The card stays read-only in normal use.** Nothing is written to it (no report, no state), so it is never
  remounted `rw`: an ignition cut mid-drive cannot leave the FAT dirty. Only the test mode writes to the card
  (and remounts it `rw` for that).

The one shared word is `<tmp>/ui_mode` (`active` | `suspended`). Writers: the key watcher (→ `suspended`),
the launcher on a second Update (→ `active`). Readers: viewer (every 100 ms), key watcher (every 200 ms).

## 2. Keys

Default `KEYS_PASS=listen`: the **buttons device is never grabbed**, so steering-wheel keys, mode, mute,
tune, eject and every app key reach the car exactly as without CarPlay. The watcher only *listens* to them.
Only the **jog rotation device** (`rotary_encoders`) is grabbed, and only **while the picture shows**
(status `state=video`) **and** the session is not minimized.

| Key (names as on the car) | While the picture shows | While minimized |
|---|---|---|
| **BACK**, **HOME**, **MENU** (CCP, head unit, rear remote) | minimize; the car also gets the press | ignored, car handles it |
| **App keys**: MAP, DEST, PHONE, MEDIA, RADIO, FM, RADIO/DMB, SETUP, Blue Link, Qibla, Sensor, NAVI, DISPLAY, AM/FM, AM, XM, DMB, DAB (head unit + CCP + rear NAVI/MEDIA/RADIO) | minimize; the car also gets the press and opens the app | ignored, car handles it |
| **Unknown key code** | minimize (a key we cannot name most likely opens something; show it) | ignored |
| **SEEK** (head unit, steering wheel, rear) | forwarded to the phone as media next/prev; the car also gets it | ignored |
| **Steering wheel MODE / MUTE / CALL / END / PTT**, tune push, eject, rear power/mode/mute/CH | nothing; the car handles it | same |
| **Volume** | MICOM-side, never a Linux event (not touched) | same |
| **Jog rotation** (CCP, EV_REL code 1) | grabbed: the car does not see it. 10 detents the same way within 3 s = minimize (if `JOG_EXIT` armed; the spin is only ours while the picture shows - before the first frame the knob is the car's) | given back |
| **Jog push / tilts** | **reach the car too** (see 3.1); the card does nothing with them | car handles it |
| **Tune knob / rear jog** (EV_REL code 0 / 2) | blocked while the picture shows (same device as the CCP jog) | given back |
| **Touch** | all of the screen goes to the phone (no strip); with `NORMAL_STRIP=1` the red EXIT is the real exit | goes to the car (window destroyed) |

The codes are the *inferred* evdev codes (docs/31 §2.2): only 36 (BACK), 37 (HOME), 16/17 (SEEK) and 82 (jog
push) are measured on the car. The app/system tables are in `x15_keys.py` (`APP_KEYMAP`, `SYSTEM_KEYMAP`);
`keymap_ok.txt` may add `app <code>` / `system <code>` lines.

## 3. Edge cases (to settle with the owner)

1. **Jog push/tilt reach the car while CarPlay shows.** `EVIOCGRAB` is per device, and push/tilt are on the same
   *buttons* device as the steering wheel. Grabbing it to swallow the jog buttons also kills the steering-wheel
   keys (the old behaviour). The press cannot be "handed back": it is gone once we read it. Options:
   (a) leave as is (today); (b) `KEYS_PASS=grab` = old behaviour, jog buttons blocked, wheel dead;
   (c) grab + re-inject the non-jog keys through `/dev/uinput` (needs a check that the car has it, and that
   Xorg/UISM take a new input device) — not built. Under the picture is whatever HMI screen was showing when
   Update was pressed; a stray jog push there is the risk of (a).
2. **BACK/HOME/app key reach the car at the same moment** they minimize us. So HOME also sends the HMI to its
   home screen under the window; MAP opens navigation. That is intended.
3. **Tune knob / rear jog are blocked while the picture shows** (same device as the CCP jog).
4. **SEEK does two things** (phone track change + car action, e.g. radio station if the car is on radio). Solved for the apps: the launcher
   gives it to who is heard, and to nobody else (launcher 1.13.0, `specs/30_launcher.md` §12), unless "SEEK controls app music" is switched off in Settings
   (on by default since 1.21.0; 1.18.0 to 1.20.0 had it off).
5. **Minimize while the phone shows something time-critical** (a call): audio is not routed through the card
   at all (no live audio), so nothing is lost, but the phone keeps running its CarPlay session.
6. **Touch while minimized** goes to the car's screen (the pointer grab is released).
7. **Update tapped during the first 45 s** (phone not yet found): treated as resume = no-op; the first run
   goes on.
8. **Ending for good** = unplug the iPhone (link lost after 6 s) or ignition off. There is no on-screen
   exit in normal use since 2026-11-29 (`NORMAL_STRIP=1` restores the red EXIT).

## 4. Config (g80x15/config.txt)

```
MODE=normal       # ask | trial | normal
PERSIST=1         # 0 = old behaviour: BACK/HOME end the session
KEYS_PASS=listen  # listen | grab
NORMAL_STRIP=0    # 1 = the old bottom strip with the red EXIT button
NORMAL_REPORT=0   # 1 = keep the RAM report (/tmp/g80probe) for diagnosis
```

## 5. Tests

`python3 tools/excursion15/test_x15.py` (section `persist`): classes, ui_mode file, grab/ungrab sequences
for HOME / app key / jog spin / EXIT, decoder suspend–resume cycles, launcher handoff order, and the
jog-spin-before-the-picture check.

`tools/excursion15/emulator_e2e.sh E12` (instance 6, `--simulate` card): encoders grabbed only while
streaming and buttons never (listen); MENU minimizes AND reaches UISM; minimized state keeps the run
and the stream alive (BACK is not an exit, the jog spin is ignored); a second Update resumes the
window and the decoder, three cycles; the jog spin minimizes while streaming; the red EXIT button
ends the run; the report stays in RAM, nothing lands on the card, no health/key logging. The fake
encoders device (SHIMS.md 5.5) makes the jog path a real evdev test.

## 6. Road trip 2026-11-29 (first long normal use) and what changed

The card ran for hours of driving. Passthrough worked: the steering-wheel keys work while CarPlay shows.
The card held **no logs**. Normal use logs only to RAM by design, so everything below comes from the
owner's report plus a re-read of the code and of the 2026-11-27 trial logs that are still on the card.

### 6.1 BACK/HOME/climate: "flashes between DIS and CarPlay, DIS has control"

DIS having control means the viewer did suspend, because it let go of the pointer grab. So the CarPlay
pixels that flashed were not our window. Our window was only *unmapped*, though. The MIX sink draws on
the EMGD overlay plane (`VideoKey 0x00990099`, **`OverlayNoClip`**, `UserOverlayControl`, docs/30
section 3.1). The factory apps draw translucent (`WA_TranslucentBackground`) over that plane. An
overlay left showing the last frame therefore comes through wherever the HMI draws transparent pixels,
and those change as its screens animate. `[I]`: this is not measured. A run's end always gave the screen
back cleanly (car, 2026-11-26). It destroys the windows and closes the X connection. The suspend path
did neither.

Changes:
* **Minimize destroys the window** after the decoder stopped (`drop_window`). That matches the end of a
  run as far as X can tell. Resume builds a **new** window, which also avoids docs/32 finding 3 (a
  re-shown window can come back under the app it covered).
* **`keep_on_top` raises only the decoder's own windows** (name `gst-launch*`). Before this, any
  top-level window that appeared during the session was moved to +0+0 and raised every 250 ms. The
  2026-11-27 trial log shows that happening to `x15_ask.py`'s window. A car popup opened by an app key
  (climate, MAP) could get the same treatment.

If it still flashes, the next step is a car run with `MODE=trial` (logs on) and a minimize. Check
whether `gst-launch-0.10` is gone (`decoders=` in `RESULT view`, plus `ps` in the report).

### 6.2 Frozen picture, strip still green (intermittent; sooner on Waze)

Green means the link and the phone's `/feedback` were fine. The 2026-11-27 trial logs show the decoder
blocking cpstream's writes for up to 0.52 s (`write_ms_max`). Nothing watched for a decoder that stops
reading for good: the viewer restarted gst only when it *exited*. The old frame then stays on the
overlay, while cpstream keeps dropping to the next IDR and asking for key frames. That matches a freeze
with a green strip. Waze sends heavier frames than Apple Maps, which fits "sooner on Waze". `[I]`

Changes:
* `cpstream` stats: **`write_busy`** is the number of seconds the writer has been stuck in one FIFO
  `write()`. The receiver copies it into the status file.
* The viewer's **`DecoderStall`**: `write_busy >= 4 s` while the picture shows, the decoder has run for at
  least 8 s, and the last restart was at least 20 s ago. Then `DecoderManager.restart()` runs: SIGINT
  (SIGKILL after 3 s), FIFO drained, key frame asked, same rung, start budget reset. Expect a second or
  two of frozen picture, then live again. The count goes to `stall_restarts` in `view_status` and
  `RESULT view`.
* The receiver's **quiet-picture nudge**: when no frame has come for 4 s while the picture shows, it
  sends `forceKeyFrame` (once every 4 s at most, never while minimized). That covers a phone that stopped
  encoding. On a static screen it costs one key frame.

* **The RAM report cannot fill `/tmp` any more.** `/tmp` is a 20 MB tmpfs. In normal use the
  receiver's Python stream path (used for any screen stream that `cpstream` does not take) still kept
  up to 6 MB per stream in the RAM report. Three such streams fill `/tmp`, and from then on every state
  file write fails silently: status, `view_status`, `keys_status`, even the exit request. The emulator
  hit exactly that (E10, 2026-11-29: BACK was seen and lost). Normal use (`NATIVE_SAVE_KB=0`) now saves
  no stream bytes on that path either, and `request_exit` falls back to an empty `exit_request` (an
  empty file still fits in a full tmpfs). `[I]`: whether the car ever took that path on the road
  trip is not known (no logs); a second screen stream while `cpstream` still owns the first is the
  trigger.

Not covered: a decoder that keeps reading but shows nothing (no back-pressure, so `write_busy` stays 0),
and phone-side causes (heat: the owner saw one overheat warning). If freezes go on after this card, the
next evidence is a `MODE=trial` run (10 min logged: `health.csv`, `x8_x15_native`). The phone-side
evidence is the iOS CarPlay debug profile, with a sysdiagnose taken right after a freeze.

## 7. Car report 2026-11-30: HOME, BACK and unplug did not end the picture

On card `feecfdc`, HOME, BACK and unplugging the phone left the picture on screen. Pulling the SD card took it
away about 30 s later. No logs were kept (normal use). The candidate causes and the structural fix are in
docs/34 §0. The card is not being patched further; the permanent XM Data app replaces it.

## 8. Car 2026-12-03 (Excursion 17): our window over the reverse camera

Measured: the x15_osd band (a GTK window with a depth-24 visual, background set with `modify_bg`, text from
Pango) was stacked above AppCamera (`windows_A.txt`/`windows_B.txt` in `excursion17/`). Over the camera
picture the owner saw **only the band's text; the box itself did not show**. Where the bottom band
(1100x250+90+456) overlapped AppCamera's bottom-right top-view button, the button turned partly see-through.
The top band of part 2 (1100x230+90+0) did not touch the button and changed nothing visible except its text.

Explanation `[I]` (fits both observations and the section 6.1 note; not measured pixel by pixel): the
camera picture is on the EMGD video plane, and the framebuffer is blended over it **by per-pixel alpha**
(the factory apps use `WA_TranslucentBackground`). A core-X background fill on a depth-24 window writes
alpha 0 in the unused top byte, so the box is transparent and the video shows through it. The text is drawn
through Xrender, which writes alpha 0xFF, so it stays opaque. Our fill also overwrote AppCamera's opaque
button pixels with alpha 0 where the band covered them.

Consequences:
- An X window of ours never hides the camera picture with its background, only with its text and with
  whatever it overwrites of AppCamera's own controls. The Apps installer band (`guide.py`, same geometry as
  the bottom band) behaves the same in R; hiding it there is not urgent (owner 2026-12-03, docs/37 M4).
- To draw an opaque box over video (a CarPlay strip, a band), alpha must be 0xFF: an ARGB visual, or
  Xrender/cairo fills rather than the window background. A depth-24 background is "see-through over video".

## 9. Holding a key: what the factory does with it (2026-12-28)

Asked for an app switcher on a held button. Read from the disassembly of `UIStateManagerDaemon` (9.2 firmware) **[V]** and
the key lines of the car logs of excursions 2, 3, 4, 6 and 17 **[M]**; MENU run in the emulator with the real UISM and Xorg **[E]** (`tests/emulator_switch.sh`), and
since then used on a car, where the hold works everywhere.

**How a hold is told.** MICOM sends a second key while the first is down: `KP_Begin` (evdev 76) = "the last key is held",
`KP_Subtract` (74) = "held very long". UISM then sends the last key's event again with `keyStatus` 2 or 3. It is not special
to the voice button, but that is the only key it was measured on (0.91-1.01 s, g80-app-carplay docs/54). No held key is in those logs.

| Key | Acts on | Held |
|---|---|---|
| BACK (CCP, head unit) | release (`late KEY P`) [M] | **UISM turns it into HOME** (`home KEY P`, event 82) |
| HOME | press, in the same millisecond [M] | no function of its own |
| MENU | goes to the app in front | no function of its own: **the app switcher**, launcher 1.14.0 (`specs/30_launcher.md` §5.6) |
| voice, RADIO, MEDIA, NAVI / DEST, SETUP, DISPLAY | - | have their own `OnHandle...LongKey` |
| MODE (steering wheel) | release | has a branch of its own (not followed to its end) |
| jog push | press, to the app in front [M] | passed on to the app in front |

So BACK, MODE and the source keys are taken. **MENU and HOME are free.** Of these, MENU does nothing in UISM itself, so inside Apps
the launcher can time press to release alone (no evdev, no grab). HOME has already gone to the home screen when a hold is
recognised, and works from factory screens too, but needs a passive evdev reader (key 37) and `want-fg`.

**MENU, in the emulator [E]:** app 25 gets its press and its release (event 83 twice). Held for 3 s it gets nothing in between that looks like a new press: UISM
turns X's key repeat off at its start (`XAutoRepeatOff`). On the home and radio screens a held MENU reaches the car as `KEY P[l]`, then `KEY P[KP_Begin]`; with
the launcher's button helper running (always, since 1.19.0), neither does. Its evdev code (38, KEY_L, by the factory's table) is right on the car, too: the hold worked there.

**Coming to the front loses the driver's screen [E].** From the radio, `want-fg` (event 136) makes UISM file app 25 as opened from home: its log goes from
`SetGuiStatesHistory(1)[7][121]` (radio) to `[112][121]` (app 25). `EVT_KEY_SOFT_BACK` then leads to the home screen, not to the radio (seen on
the screen; the radio's sound was not looked at). Going back to the radio would need its own key event, and nobody tells app 25 what was in front.

To check before using HOME: whether MICOM's held mark makes UISM go home a second time (its HOME case does not look at `keyStatus`), which would cover the switcher.
