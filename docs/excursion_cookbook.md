# Excursion cookbook: how to build a card that answers a question only the car can answer

An **excursion** is one trip to the car with one prepared SD card or USB drive. The owner puts it in,
presses Update, does what the screen says and brings it back. The report on the card is the whole
result. Everything in this platform that touches the car (the shell, the launcher, the installer, the
apps) was built on facts measured this way. Earlier guesses taken from firmware files and the
emulator were wrong often enough that we trust only what the car itself reported.

This document is enough to build an excursion as good as ours without seeing any of them. It has the
rules, how the head unit runs a card, a working template (`examples/excursion/`), the test ladder, the
traps that cost us days, and how to write the result down. It is written for the 2017-2020 Genesis G80
9.2" head unit; section 11 says what to check first on another vehicle or model year.

Evidence tags used below: **[C]** car-proven, **[V]** verified in firmware sources or binaries or in
the emulator with real OEM binaries, **[I]** inferred (not checked).

---

## 1. The rules (none of them is optional)

1. **We cannot brick the vehicle.** Your first card on a unit writes nothing to it. A card that
   writes must hold a measured reason for every write, check everything before the first write, and
   leave the unit as it was if any check fails. "Tolerate and continue" past an unexpected answer is
   how ECUs get stranded: stop and report instead.
2. **Measure, don't guess.** Ask the car only what the firmware and the emulator cannot tell you, and
   record the answer with its evidence. One car data point once broke a message format that three
   independent implementations (parser, mock and emulator shim) agreed on. All three had copied the
   same wrong assumption.
3. **The card commands the person.** The owner does not read documents and takes no notes. The card
   is the checklist: one instruction at a time, a countdown, automatic detection, and at most a few
   touch questions at the end (section 4).
4. **Nothing waits forever.** Every step has a time limit, every command a deadline, and a run with
   nobody at the car ends by itself with a complete report. Test that before anything else.
5. **Emulator before car.** Run the card through the real OEM update path in `emulator/g80emu`, with
   real OEM binaries and the factory media layout, before it goes near the car (section 7). Record
   every place where the emulator differs from the car in `emulator/SHIMS.md`.
6. **Leave nothing behind.** A restart must undo everything a read-only card did. Nothing of the card
   keeps running after it ends, and `/` and the card are read-only again.
7. **One question per card, or a few that belong together.** A small card gets a clear answer. A
   card with twenty measurements gets twenty half-answers and a long run that the owner abandons.

**Never, on any card** (unless a write is the measured, reviewed purpose of that card):

* open `/dev/micom` or the GPS serial port (`/dev/ttyPCH1`). They have exactly one reader, and a
  second reader starves the car's own software. Listen to the data on D-Bus instead (section 5).
* send on a vehicle bus or call an OEM D-Bus method. Listening is fine.
* write to `/`, `/app`, `/etc` or `/usr_data`, or flash any ECU.
* `cat` files under `/sys/module/*/parameters`. One of them blocks forever in an uninterruptible
  read [V, emulator].
* take a card that is armed for the Apps installer, or the OEM map card, and put your own root files
  on it. The template's `make_card.sh` refuses both.

## 2. How the head unit runs a card

The factory update path is the way in. No key, no shell and no exploit are involved [V, C]:

| Piece | What it is |
| :-- | :-- |
| Medium | FAT32, MBR, partition 1 (the slot is mounted as `vfat` only; an exFAT card is not mounted). Above 32 GB: docs/06 §2, "Card size". SD card in the dash slot (mounted at `/navi`) or USB drive directly in the console port, no hub (mounted at `/rw_data/media/front_usb/<label or volume id>`; `/media` is a symlink, so `/proc/mounts` never shows `/media/...`) |
| `.lge.upgrade.xml` | The manifest. The head unit compares its `<version>` and `<build-date>` with the installed software. **Older = the Update button stays grey.** The same version or newer enables it. Our builders copy the manifest of the update you downloaded and stamp it as that version + 1 (`tools/bump_upgrade_version.py`), so Update is offered whatever the car runs (docs/06 §2) |
| `<name>.ver` | A plain-text CRC list from the same update. The lines for `AppUpgrade` and `.lge.upgrade.xml` must carry the signed CRC32 and size of the files on the card (`tools/update_checksum.py`). Nothing is cryptographically signed |
| `AppUpgrade` | Your program. When the owner presses Update (Settings → General → SW Info/Update, or OK on the "update found" popup), the head unit copies it to `/tmp/AppUpgrade` and runs `sudo -E -n /tmp/AppUpgrade -SD` (or `-USB`) as root, with the HMI's environment [V, C] |

Facts measured at the car that shape every card:

* The dash SD card is picked up within seconds of boot on later runs [C]; one run started 21 s after
  boot. Do not design around a long wait, but do not need the card at boot either. A card that is
  **not** a map card, put in while the unit runs, makes the navigation app complain first; the
  "update found" popup followed 72-150 s later in the emulator [V, emulator]. Settings → Update works
  as soon as the button is enabled.
* The map card is also an update medium; it carries the factory `AppUpgrade` and an unstamped
  manifest. A USB drive stamped + 1 in the console port ran its own `AppUpgrade` with the factory map
  card in the dash, on several excursions [C]. Which medium runs when **both** are stamped (two of our
  cards, or our drive with a map card armed for the Apps installer) has never been measured: never
  put two stamped media in the car. For an SD excursion the owner takes the map card out (the map
  then says it has no map data, which is harmless), and the card's pointer line says so.
* `/navi` is mounted read-only outside the update run. Remount the card read-write only while you
  write your report, then remount it read-only.
* `/etc/version.txt` lists the build of **every region**, one per line, and the first line is not the
  car's own [C]. Look for the line you need; never take the first.
* The unit's Python is 2.6.4 with `hashlib` [C]. PyGTK, X (`DISPLAY=:0`, `XAUTHORITY` in
  `/home/meego/.Xauthority`) and D-Bus are there. There is no `gzip`, `timeout`, `xdotool` or
  `dmesg -w`, and busybox `sleep` may not take fractions.

## 3. The shape of a card (the template)

`examples/excursion/new_excursion.sh <n> <folder>` copies the template to your own repository with
the names filled in. The template is a complete, tested, read-only excursion: a **unit survey**
(versions, Python modules, storage, input devices, display, tools) with three guided steps and one
touch question. It is the right first card on any unit. Then change what it measures.

```
<folder>/
  AppUpgrade        launcher + worker (bash, runs on the unit)
  x<n>_run.py       the run: the screens, the measurement, the report (Python 2.6)
  make_card.sh      builds the card folder; runs the tests first; refuses the map card / an armed cartridge
  test_x<n>.py      host tests (Python 3): texts, budgets, unattended run, hang, safety, the card builder
  emulator_e2e.sh   the run through the real OEM update path in g80emu
```

On the card: `AppUpgrade`, `.lge.upgrade.xml` (+1), the `.ver`, and `g80x<n>/` with the run script,
the guide modules from `sdk/python/g80guide/`, `CARD_ID` (random, new on every build) and `BUILD.txt`.

**The launcher** (what the head unit runs), in this order:

1. Find **our** medium: a mount that holds `g80x<n>/` with the run script and a `CARD_ID`, and never
   one that holds `Bin/AppNavi` (the map card). No medium or no `python` = exit 0, silently.
2. **One run at a time.** A live `worker.pid` = exit 0. (A day of car runs once had four
   overlapping runs: two fought over the CPU and one wiped the next run's files mid-copy.)
3. Copy the toolset to `/tmp/g80x<n>` and **verify every file** (`cmp`). A half-copied toolset once
   ran a garbage session. Missing or different = exit, nothing runs.
4. Start the worker detached (`setsid`, stdin `/dev/null`) and wait for it to end.

**The worker:**

1. Report folder in `/log_data/g80x<n>/x<n>_<stamp>` first (fallback `/tmp`). The card can be pulled
   at any moment; the unit's own storage cannot. No `:` in names (FAT).
2. A `phase` file (`run`, `save`, `finish`, `done`) that the emulator test can watch.
3. The run script: screens and measurement. Each child has a deadline; a timeout is a result
   (`RESULT survey=timeout`), not a hang.
4. `DONE`, `sync`, then **save the report to the card and verify it** (`cp -r`, `sync`, `diff -rq`,
   then a `.saved` marker). Reports from earlier runs that never reached the card are saved too.
5. The closing screen says whether the report is on the card. It is the last thing shown.

**The run script** keeps every text and time in one table (`TEXTS`, `SUBS`, `STEPS`, `QUESTIONS`) so
the tests can check them. It has one sub-command per phase (`survey`, `run`, `finish`) and test hooks
in the environment: `X<n>_ROOT` (a fake unit root), `X<n>_TIME_SCALE`, `X<n>_NO_OSD`, `X<n>_NO_ASK`,
`X<n>_TEST_HANG`.

**The report** (each file small and plain text, so the next person can read it without tools):

| File | Content |
| :-- | :-- |
| `SUMMARY.txt` | first line `RESULT key=value ...`: the whole answer on one line; then a few plain sentences |
| `facts.txt` | `key=value`, one per line: every number that decides something |
| `guide.txt` | every step: shown / ok / timeout, with seconds |
| `answers.txt` | `id=answer` for every question (`no-answer` if nobody tapped, `unasked` if the window never came up) |
| `run.log` | the worker's timeline |
| raw files | what the measurement saw (`unit.txt`, `input.txt`, ...), each section headed with its command |

## 4. Screens: the card commands the person

The engine is in `sdk/python/g80guide/`: `x15_guide.py` (steps, detection, countdown, results),
`x15_osd.py` (the big-text window), `x15_ask.py` (touch questions), `x18_strip.py` (the top band),
`x15_keys.py` (hard keys and the jog dial through evdev), `py26_lint.py`. Reuse them and don't
invent a new style. The person at the car has learned this one.

**Rules** (the tests check the measurable ones):

* **One instruction at a time.** At most 8 words and 60 characters, plain imperative words, with keys
  named as printed on the car (`BACK`, `HOME`, `SEEK NEXT`, `JOG`). Big text: 44 pt in the window, at
  least 26 px in the band.
* Every prompt shows **`Step n of N`** and a **live countdown** in whole seconds.
* **The card detects the action itself** (a key through evdev, a touch, a USB device appearing, a
  link state, a log line) and confirms with `OK` for 1.5 s, then moves on. Nobody waits out a timer
  after doing the right thing.
* **Time = 4 s of reading + the action.** Measured allowances: a key 12-14 s, a touch 12 s, plugging
  in a phone or cable 45 s, leaving an app 25 s, one question 12 s, an intro 8 s. If the action is not
  detected in time, show `No response - moving on` for 2 s, record `timeout` and go on.
* **Never ask the person to write down or remember anything, and never ask what the card can
  measure.** Ask what only a person can see (what the HUD or cluster showed, whether a warning light
  came on) afterwards, as at most 6 questions with big buttons (at least 300×130 px), 12 s each,
  default `no-answer`. Ask a question only when it applies (the touch question only if a touch step
  ran).
* **"Does it matter what we are covering?"** When the person only looks elsewhere (the HUD, the
  cluster) and answers, a full-screen window is fine. When the step needs them to act in an OEM app
  (set a route, change a setting), nothing may cover it or catch touches meant for it. Use the top
  band (`x18_strip.py`: 1280×88 inside the status bar, never grabs) and open no question window during
  that step. Prove it in the emulator with a screenshot before and during the step: only the top
  band may change. (The person once could not press through a centred pop-up that was raised every
  250 ms.)
* **Anything that can trap the screen needs an exit that works without instructions**: a hard key
  read from evdev, an on-screen button not under a video overlay, or a fixed run time. Prove the exit
  in the emulator first.
* **Tone:** say what to do. Results are `OK` or `Not detected`. Nothing on the screen blames the
  person.
* The closing screen is up to the card, for example "Finished. Remove the card." with "Keep this
  card. Nothing to write down." under it.
* The written pointer for a car visit is **three lines at most**: where the card is, "insert it,
  press Update, do what the screen says, bring the card back", and any physical prerequisite (the
  phone in the console port). Never a checklist: nobody reads it at the car.

**Window facts** [C unless marked]:

* The front display is the top 1280×720 of a 1280×1440 X screen. `x15_osd` sits at a fixed place on
  it, and the Apps installer moves it to a bottom band so the home tile stays visible.
* The window manager's status bar (the top 93 px) is another X client. Under a pointer grab, buttons
  at y < 93 never get the touch. Hit-test touches yourself or keep buttons lower.
* A widget UI needs a pointer grab with `owner_events=True` (the buttons get their clicks and
  nothing reaches the HMI underneath). A window hidden and shown again stays under the app it
  covered. Only `XRaiseWindow` from another X client brings it back up.
* Over the hardware video plane, a depth-24 window's background is see-through and only its text
  shows. Opaque boxes over video need ARGB fills. The reverse camera still comes up in R while a card
  runs.
* Hard keys and the jog dial: X keysyms are not reliable (the X keyboard grab fails and tilts never
  arrive). Read `/dev/input` through evdev with `EVIOCGRAB` (`x15_keys.py`). With the grab, a jog
  push no longer reaches the HMI. Rotation is `EV_REL` on the rotary device, positive = clockwise.
  **Every exit path must release the grab** (the kernel releases it when the process ends).
* Do not guess key codes. Learn them on the card ("Press BACK", "Press BACK once more") and confirm
  them, and fall back to a safe mode (a short fixed run, any unknown key exits) when the confirmation
  fails.
* Place touch targets on the side of the person meant to use them: the passenger is on the right in
  a left-hand-drive car, and the far bottom-left corner is out of their reach.

## 5. Measuring without disturbing

* **Logs first.** The HMI logs to `/log_data/log/log.log`: app launches and registrations
  (`Launch <APP>`, `Register <APP>`), the update version compare
  (`Upgrade Version Compare Result:[n]`), every 10th GPS fix. Tail it with a line-count baseline, so
  you read only this run's lines.
* **D-Bus: listen, never call.** Add a match rule for the signal or method you need on the session
  bus as `meego` (this dbus-daemon refuses the `eavesdrop=true` key but eavesdrops anyway). **Your
  filter must return HANDLED for every method call not addressed to you.** Otherwise libdbus sends
  an UnknownMethod error to the real caller for each one (measured: 19 of 19 calls got an error
  without the guard, 0 of 199 with it).
* **GPS:** the navigation app (or the GPS app when there is no map card) is the only reader of the
  serial port. It sends `SetGPSRawData` on the session bus at about 1 Hz (1e-7 degree, speed in cm/s,
  heading, fix, UTC). Eavesdrop on that. A fix older than 3 s or flagged invalid proves nothing.
* **Is the car parked?** Measure it (GPS speed, a speed frame that is sent only on change and so
  stays silent while parked) and ask only when nothing can be measured. Moving = stop the step.
* **Vehicle bus:** read-only unless a card's whole purpose is a measured, guarded send. A guarded send
  allows only known frame ids and shapes, a frame budget and a minimum gap, only while parked and
  only while the OEM sender is idle. It stops for good on any error frame or error-counter rise, and
  always puts back the last frame the OEM sender sent.
* **Time:** log `/proc/uptime` with your own timestamps so your logs line up with `dmesg`. Take
  `dmesg` snapshots before and after: there is no `dmesg -w`.
* **Screens:** capture with `xwd` if you need proof of what was shown, but log what you drew (the
  message file) as well. The emulator test reads that file.
* **The unit's own Python is the best test of what the unit can do.** For example, the installer
  patches the unit's label files on the car. An excursion first proved that the car's Python 2.6
  makes byte-identical output to the Mac's, and that the car's shared libraries are byte-identical to
  the firmware we link against.

## 6. Head unit traps

| Trap | Do this |
| :-- | :-- |
| Python 2.6.4: no set/dict comprehensions, no `with a, b`, no `'{}'.format` auto-numbering, no `argparse`, `OrderedDict`, `check_output` or `Popen(timeout=)` | `python3 sdk/python/g80guide/py26_lint.py <files>` on every on-car file (the builder runs it) |
| A process blocks in D state (uninterruptible) and `wait` never returns | Never `wait` on anything that can hang. Poll with a deadline (`x15_common.run_cmd`), kill at the deadline, record "killed" |
| glibc 2.15: `clock_gettime` is in `librt` | A native helper links `-lrt`, or makes the syscall (not `gettimeofday`: next row). A test checks every undefined symbol against the unit's libraries. A native build that falls back silently to a slow path once hid a broken build: make the fallback loud |
| The wall clock jumps while programs run: the kernel sets it from MICOM every 30 s, once 16 years forward 64 s after a boot | No deadline in wall time. C: `clock_gettime(CLOCK_MONOTONIC)`. Python 2.6's `Condition.wait(timeout)`, `Event.wait` and `Queue.get(timeout)` use `time.time()` too: call `x15_common.steady_time()` first |
| busybox `ps` truncates command lines | `pgrep -fl`, or read `/proc/<pid>/cmdline` |
| `/` and `/navi` are read-only | Remount only the card, only while writing the report, then back. Never `/` on a read-only card |
| FAT: no `:` in names, no modes, no symlinks | Stamp names `YYYYmmdd_HHMMSS`. A listing carries the modes when they matter |
| `/navi` is made read-only by another program while you write (seen in the emulator, 2026-12-22) | Keep one file on it open for writing for as long as you need it: the kernel then refuses the read-only remount. Close it before your own |
| A card pulled while a program holds it leaves a dead `/navi` mount: the next card is `mmcblk1`, and the update offer may not come (emulator) | Hold nothing open on the card longer than needed. The launcher clears it from 1.9.3 on; before that, a restart does |
| The card is pulled mid-run | Report in `/log_data` first. Copy to the card at the end, verified, with `.saved`. The next run saves unsaved reports |
| A run hangs, and nobody knows whether the card is still in use | Car off, open the driver's door, then pull the card. See "Power off and pulling the card" below |
| The person presses Update twice | One run at a time (pidfile + `kill -0`) |
| A toolset copied half | `cmp` every file after the copy; a mismatch runs nothing |
| A "helpful" automatic fallback that writes hidden state (once: a link loss switched every later run to a decoder that could not keep up) | No hidden state. One visible setting in a config file on the card, with its default logged |
| A number read from a binary format comes out negative half the time (once: a random 64-bit id written as signed) | Mask to unsigned where the protocol means unsigned. Keep the measured bytes from the car as a regression test |
| The HMI stops reacting in the emulator | Usually the HMI state manager deadlocked, not RAM. Check its watchdog kick in the MICOM log before blaming resources |

### Power off and pulling the card

From one 2017 G80 (2026-12): **[log]** = read from its logs, **[owner]** = seen by its owner. Check it again on
another model year.

* **The unit shuts down for good when the car is off and the driver's door has been opened** [owner]. The reset
  pinhole in the panel's fascia also restarts it [owner].
* **It restarts, it does not resume** [log]: after the car had been on and was switched off, the next start was a
  fresh boot every time (over 20 cases), and no log shows a suspend. Uptime starting again from zero is the proof.
  The unit also boots with the car still off and then logs for up to about 6 minutes; starting the car in that
  time continues the same boot.
* **What shows that it is still on:** any image on the display, even with the backlight off, and the whirr of the
  fan or DVD drive [owner]. Nothing else is visible from outside.
* **The factory design already cuts the card off without a clean unmount** at every shutdown. The factory mounts
  it read-only; a card of yours that is writable at that moment can lose its last unsynced lines, so `fsync` the report.
* **Normal kernel lines for a card** [log]: `mmc0: new ... card`, `mmcblk0: ... (ro)`, `mmcblk0: p1`. The `(ro)` is
  routine: a remount to read-write still works. In 33 logged insertions, errors came only within a second before
  a removal, after it, or as FAT messages left over from a card pulled earlier.
* So: never pull a card during a system update, and take it out with the car off. Extra watching of `mmc`
  messages may then be redundant on a read-only card.

## 7. The test ladder (all of it before the car)

1. **Host tests** (`test_x<n>.py`, Python 3, seconds): the text rules and time budgets; the
   measurement on a fake unit root; **an unattended run** (time-scaled) that ends by itself with a
   complete report; **a hang** that is cut off at its step limit; the closing step; safety greps
   (no `remount,rw /`, no MICOM or GPS device, no D-Bus sends in the measurement); the card builder
   (version + 1, `.ver` lines re-stamped, files present, a rebuild keeps `reports/`, refuses the map
   card and an armed cartridge); `py26_lint`. The card builder refuses to build when they fail.
2. **Emulator E2E** (`emulator_e2e.sh`, minutes, `emulator/g80emu` with your own firmware dump,
   docs/10). The card goes into the SD slot (or USB port) as a FAT image. **The real OEM HMI must
   offer Update for it and stage its `AppUpgrade`** (`cmp /navi/AppUpgrade /tmp/AppUpgrade`). The test
   then starts it the owner's way: tap OK on the factory "update found" popup (its log line is
   `ShowPopupWithButtons 1 41`), so the head unit runs `AppUpgrade` itself. A card started any other
   way while that popup is up runs **under** it: the popup covers the card's window (found while
   testing the template). Test at car timing (time scale 1). At least:
   * a run where nobody touches anything (every step times out, questions end as `no-answer`);
   * a run where the test plays the person (tap where `x15_ask` says the button landed, keys and jog
     through the web panel API `/api/touch`, `/api/key`; hardware inputs at the device boundary:
     MICOM, CAN, GPS serial, media events, never a high-level stub);
   * screenshots of each step as evidence;
   * the report saved to the card (`diff -rq`), the system untouched (listing or hashes before and
     after), `/` and `/navi` read-only again, nothing of the card left running.
   Use your own emulator instance (`G80_INSTANCE`); never stop or reuse another agent's instance.
3. **A stand-in is not the car.** Whatever the emulator fakes, say so in the card's write-up. Once an
   ECU update stand-in answered "success" without running the ECU's own installer. The real
   installer rejected a package layout that the stand-in had accepted, and the ECU was stranded in
   recovery. Any package another ECU will install needs a host test against that ECU's own installer
   logic, not just a stand-in.

## 8. Building and writing the media

* `make_card.sh <card root> <factory update folder>`: the update you downloaded for your own car
  provides the manifest and `.ver`. Nothing of it is committed anywhere.
* Use a separate card or drive with its own label (we label them `G80X<n>`). Back up what is on it
  first (a `tar` with the date in the name), and leave other folders on it alone.
* Write, then: `sync` → `diff -rq <built folder> <volume>` → `cd /` → `diskutil eject <volume>` →
  confirm the eject. Never an eject flag that skips the verification.
* Record in the write-up which card holds which build (`CARD_ID`, date and time).

## 9. Writing the excursion down

One document per excursion, written **before** the car run and finished after it, with these
sections:

1. **Why**: the decision that waits on the answer.
2. **What it answers**: a table of *question → how the card answers it → where in the report*.
   Also say what it does **not** answer, and why.
3. **What the person does**: the step table (text on screen, time, what the card detects). Include
   the total time and what an unattended run does.
4. **Safety**: what the card writes (only these paths), what it never touches, every guard and what
   it protects. Then "what could still go wrong", honestly.
5. **What it records**: the report files.
6. **Turning the result into decisions**: for each possible answer, what changes in the code.
   Written before the run, so the result cannot be read to fit a wish.
7. **Tests**: host checks, the emulator runs with their numbers (passed / failed, date, instance).
8. **Media**: which card, written when, verified how, backed up where.
9. **Status**: built / emulator-proven / car run (date, report path, the `RESULT` line, the facts
   learned, what changed because of them).

Tag every fact [C], [V] or [I]. Keep a hypotheses table ("H1: ... tested by ... [I]") and settle each
one with the run. When the build deviates from the plan, add an "as built" table: *where, what, why*.

## 10. After the run

* Copy the whole report off the card before anything else. Keep the raw files. Re-analyses get
  their own files next to them.
* Read `SUMMARY.txt` and `facts.txt`, then check the claims against the raw files.
* Write the car facts into the platform docs at once, tagged [C], with the run's date and report
  path. **A car fact overrides an emulator or firmware-derived claim.** Fix the claim where it was
  written, and say what was wrong.
* A failed run is data. Find the cause in the report before building the next card. Never rerun a
  card that writes until you understand why it failed.
* If the emulator disagreed with the car, the emulator is wrong somewhere. Find where, fix it or
  record it in `emulator/SHIMS.md`, and look for the same mistake elsewhere. (A grey Update button in
  the emulator was once taken for car behaviour. The real cause was that the emulator's SD and USB
  controllers sat at different PCI addresses from the car's, and the factory udev rules match exact
  paths.)

## 11. Another vehicle or model year

Nothing above can be assumed on another unit until a survey card shows it. Start here:

1. **Get your own firmware**: the official update for your own car, decrypted and unpacked with the
   key its own updater carries (docs/10 §2a). Read the update path in it: who copies and runs the
   update program, with which arguments and as which user, and how the version compare works. Look
   in the HMI's state manager and its settings app. Find the manifest names (your `.ver` is named
   after your model).
2. **Build the survey** from the template. Change the constants that are ours: the map-card marker
   (`Bin/AppNavi`), the mount points (`/navi`, `/rw_data/media/...`), the user (`meego`) and
   `XAUTHORITY`, the screen geometry in `x15_osd.py` (`W`, `H`, `X`, `Y`; the template's survey
   measures the real one), and the label text rules if the screen is smaller.
3. **Make the survey work with no screen at all.** If PyGTK is missing or X differs, it must still
   finish and write its report. The template does: a window that cannot start is skipped and
   recorded.
4. **Emulate if you can.** `emulator/g80emu` boots this unit's firmware. Another firmware needs its
   own machine model, PCI layout and stand-ins. Until you have that, keep your cards read-only and
   very small.
5. Only when the survey is back: decide what the second card asks. Every later card reads its facts.

The legal basis we work under is the US DMCA §1201 exemption for diagnosis, repair and lawful
modification of your own vehicle (docs/10 §2a). Work only on a car you own, with an update you are
entitled to. Never publish OEM bytes: firmware, keys, files from the unit, or captures from the car.

## 12. Definition of done (before the car)

- [ ] The write-up exists with sections 1-6 and 9 (status "built"), and every fact is tagged.
- [ ] `test_x<n>.py` passes, including an unattended run and a hang.
- [ ] `py26_lint` passes on every on-car file.
- [ ] The emulator E2E passes at car timing: the real HMI offered Update and staged the card; an
      unattended run and a run playing the person both ended by themselves with complete reports; the
      system was untouched; screenshots saved.
- [ ] Every emulator stand-in the run relied on is in `emulator/SHIMS.md` and in the write-up.
- [ ] The card is built with `make_card.sh` (tests ran), written, verified (`diff -rq`), ejected, and
      recorded (`CARD_ID`, time).
- [ ] The pointer for the visit is three lines at most.
