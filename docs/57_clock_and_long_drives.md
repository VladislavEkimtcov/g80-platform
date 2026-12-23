# 57. The unit's clock jumps, and what a long drive piles up

2026-12-22. An audit of everything of ours that runs on the car, after two faults of the same two kinds: a log that filled
`/tmp`, and a program that restored a file over a newer one. Fixes: CarPlay 1.6.1 (g80-app-carplay `specs/80_carplay.md`
section 14), system 1.9.1 (the installer's guide), and 1.9.2 / 1.9.3 for the later sections.

## 1. The clock (measured on a car)

The kernel prints `Configured system time to MICOM time of ...` every 30 s and sets the clock (UTC) from MICOM. In 246 of
these steps:

* normal: at most about 1.2 s;
* once, the clock had started at its default date and went **503,020,678 s (16 years) forward, 64 s after the boot**, with our
  service already running;
* once 6 h, at 7 s of uptime, before anything of ours.

A step back has not been seen; setting the clock back by hand should cause one. The time zone and daylight saving do not
(the clock is UTC).

A deadline kept in wall time ends at once on a step forward, and hangs for the length of a step back. Python 2.6's
`threading.Condition.wait(timeout)`, `Event.wait` and `Queue.get(timeout)` use `time.time()` too. So: **monotonic time only.**
C: `clock_gettime(CLOCK_MONOTONIC)` (librt, or the syscall). Python: `x15_common.steady_time()` called first (cards, the
guide), or CarPlay's `cp_clock`.

## 2. What was found

| Found | Shown by | Effect on the car |
|---|---|---|
| Spoken directions stored in `/tmp` with the audio relay off | test: bytes sent = bytes stored, 0.5 to 3.4 MB per direction | a dozen or a few dozen directions fill the 20 MB RAM disk of the whole unit |
| A thread and a socket left per spoken direction | test: 40 directions, 4 -> 44 threads | the 32-bit receiver runs out of threads after some hundreds |
| `cpstream` keeps the ports of a killed receiver | test: `Address already in use` | after a drop on a bad cable no reconnect until the unit restarts |
| Timers on the wall clock (about 200 places, installer guide included) | car log, code | waits that end at once or hang; the guide could say "did not finish" during a running install |
| Camera window names kept per window id | code | the picture might not make room for the reverse camera |
| Engine pid file trusted | code | a wrong program signalled, or CarPlay not starting by itself |
| `dh_car_model` read at import of `g80usb`; module parameters wait behind one kernel lock | emulator: a process stuck for good, not killable | none seen (the car answers at once); now 2 s at most |
| The factory's staged update copied while it is still written | test | half an update brought back |

All fixed. None of them was seen on a car; they came from tests, code and the emulator. Checked and fine: the logs of
launcher, shell, services and apps are all capped, and the C code used monotonic time already.

**Open:** CarPlay's warm decoder makes room for the reverse camera only. The factory USB video player uses the same video
sink. QEMU has no such decoder, so only a car can show whether the two get in each other's way.

## 3. The car's pop-ups while Apps is in front (fixed in system 1.9.2; emulator-proven, not yet seen on a car)

The HMI state manager (UISM) does not draw its pop-ups. It sends `EVT_SHOW_POPUP` (event 9, 9,620 bytes) to the app in front,
which draws them and answers with `EVT_POPUP_RESPONSE` (128). Our shell ignored the event up to 1.9.1: with Apps open, an
inserted update card was announced in the log and nothing showed. That held for every pop-up of the car. The format, the
answers and the rules are in `specs/10_shell.md` §3.1 and `specs/30_launcher.md` §5.3. What they rest on:

* **Layout:** the debug information of the factory pop-up plugin, its code, and captures of two pop-ups on the bus agree. The
  installed struct has one int32 more at the end than the source header says.
* **Answers:** Cancel and "replaced by another pop-up" were captured from the factory Home app. OK, timeout and a touch beside
  the pop-up come from the plugin's code; OK is proven by its effect (the update starts).
* **BACK**: UISM closes the pop-up itself (event 10 to the front app, no answer). **HOME**: event 10, then the background request.
* An inserted card gives two pop-ups within 0.3 s: 26 "Navigation is currently unavailable." (one button), then 41 "If you
  press 'OK', the update will start." On a card without maps 26 shows over Apps too: press its OK.

**On 1.9.1 or older:** insert an update card with the Home screen in front.

## 4. A card pulled while its app runs (fixed in system 1.9.3; emulator-proven, not yet tried on a car)

Sometimes the unit shows only pop-up 26 and never offers the update. Likely cause: the card was pulled while an app from it
was running. udev's `umount` finds it busy and nobody tries again, so a **dead `/navi` mount** stays and keeps the old block
device alive. The next card becomes `mmcblk1`. The factory udev rule mounts only `mmcblk0p1`; the automounter mounts the
other one later, and UISM can look before that. In the emulator UISM read the card in 19 of 24 inserts with a dead mount,
and in 12 of 12 after it was unmounted.

From 1.9.3 on the launcher unmounts the dead mount itself (`specs/70_cartridge.md` §3). Before that: take the card out and
insert it again, or restart the car.

## 5. An installer run that changed nothing (fixed in system 1.9.3, installer v8; failure seen in the emulator only)

A service that saves a setting makes `/navi` writable and, about 0.3 s later, read-only again. An installer that started in
between took the card for writable; then every line of its report failed, each counted as a failed check, and the run ended
with "no change" and no result on the card. In the middle of the disarm it could have left a half-disarmed card.

Now the installer keeps its report open for writing for the whole run, and the kernel refuses to make a file system
read-only while a file on it is open for writing. Under a constant attack 70 of 71 attempts during a restore were refused,
and the restore was complete.

It can happen on a car: in one real install (installer v7, 45 s after the boot) the CarPlay service wrote its last line to the
card 1 to 2 s before the installer started. That install was complete, like the three before it.

## 6. An app that closed the moment it was opened (fixed in system 1.9.2)

"Durak stopped" right after its tile was pressed (exit 1, `G80_WID 0x...: no such window`). The launcher flushed the "make a
window" request and started the app; on a busy unit the X server served the app first. In every release up to 1.9.1. Under
artificial load 1.9.1 lost 5 of 8 starts; with the fix (`XSync`, `specs/30_launcher.md` §5) none of 9 under more load, and none
of 20 on a quiet unit.
