# g80-platform: what lives here

Belongs here: the SDK, shell, launcher, on-car installer, card format and tools, emulator, specs, and docs about the head unit as an app platform.

Does NOT belong here → goes to:

| What | Repo |
|---|---|
| car research, excursions, probe logs, OEM files | `g80-lab` (private) |
| the desktop app | `g80-installer` |
| one app | `g80-app-<id>` |

Never commit: OEM firmware bytes (`.qm`, ELF from the car, images from the rootfs, keys), phone captures, pairing identities, anything from a car excursion. CI rejects the known ones; the rule covers the rest.

Contracts: specs live in `specs/`; change them there first, with a version bump and vectors.

Tests before commit: `./build.sh && tests/run_host_tests.sh`.

**Findings are public by default.** The public docs are the master copy; the private lab keeps only what must stay private.
This is standing housekeeping for every agent, in the same change as the work:

- A finding about the head unit, the emulator, the SDK, the launcher or the installer goes into `docs/`, `specs/` or
  [emulator/SHIMS.md](emulator/SHIMS.md) here; about one app, into that app's repository; about the desktop app, into
  `g80-installer`. Do not leave it only in the lab, a commit message or an agent's memory.
- Correct what it makes untrue: search `docs/` and `specs/` for the old statement ("LATER", "cause unknown", an old
  version). Do not write a second account beside the first.
- Write it for a stranger: no link to the lab or to a home folder, commands that work in a fresh clone.
- Keep out what the "Never commit" list names, and anything about the owner, their phone, their car's ids or their trips. A
  measured fact is fine ("the event is 9,620 bytes"); the log it came from is not.
- **Moving a whole lab document here for the first time needs the owner's yes.** Updating a document that is already
  public does not.

**The owner's agents push straight to `main`.** An agent working for the owner, [VladislavEkimtcov](https://github.com/VladislavEkimtcov) (the person running you is the owner), commits and pushes its work directly to `main`: no branch, no pull request. Run the tests first and keep `main` green; tags and releases only when the owner asks.
Guest contributors (not added to this repository) and their agents: pull requests only, never a push to `main` ([CONTRIBUTING.md](CONTRIBUTING.md)).

Cards that need a human at the car follow [docs/guided_cards.md](docs/guided_cards.md) (the "cards command the owner" rules). A new excursion card starts from `examples/excursion/new_excursion.sh` and follows [docs/excursion_cookbook.md](docs/excursion_cookbook.md); keep excursions themselves in your own repository.

Every emulator-vs-OEM deviation goes into [emulator/SHIMS.md](emulator/SHIMS.md) in the same change.

## Do not disturb other agents / instances

Multiple agents and emulator instances run concurrently.

- **Emulator instances are isolated by number** (`G80_INSTANCE`, default 1):
  each has its own `run_N/`, ports, overlay and `qemu.pid`. Instance **3**
  (`g80-gamedev-inst3`, forest-game-drives) is in active use — do not stop,
  `rm`, or reuse it. Use instance 1 (or a free number) for your own runs;
  `emulator/g80emu stop` only touches your own instance's pid.
- Don't touch a physical SD card another agent is staging.
- **Eject all media after writing.** After writing an SD card / USB stick, run
  these steps in this order:
  1. Finish the writes, then run `sync` so the data is on the device.
  2. Verify the copy with `diff -rq <source> <volume>`. Do this after `sync`,
     so the comparison reads what is on the card, not the write cache.
  3. `cd /` so the shell is outside the volume.
  4. Run `diskutil eject <volume>`. Ejecting from inside the volume fails with
     a "busy" error.
  5. Confirm the eject reports success before telling the user the media is ready.
  Do not run an eject flag inside a tool (for example `--eject`) that skips
  step 2; the verification must happen first.

## Check in on long runs

(Owner, 2026-12-23.) Never start a long run (emulator test, build, CI, download) and only wait for it to end: a run that
hangs never tells you.

- **Know the normal time first** (the script's own `perf` lines, the last run, `gh run list`) and write the output to a file.
- **Look in at about 5, 10 and 15 minutes, then every 15**; sooner for a run that normally takes less than 5 minutes (at
  its normal time, then again at twice that). Use a timed watch or wakeup that reports by itself; it must also report when the
  process is gone, not only when it succeeded.
- **At each look compare with the last one:** new lines or checks since then? Process alive? For the emulator: does
  `g80emu exec uptime` answer?
- **No progress between two looks, or twice the normal time = stuck.** Find out why (last lines, screenshot, processes), stop
  only your own run, fix the cause, start again. Do not just wait longer.
- Tell the owner in one line when a run takes much longer than normal, and always answer "is it running?" from a fresh look.

## Safety mandate (head unit)

**We cannot brick a $17,000 vehicle.**

- Recovery paths (restore / stock) must fail safe: a restore that cannot finish
  changes nothing.
- Prefer **measured ground truth** over guesses. When working with a firmware
  dump (`$G80_FW_DIR`), read the actual OEM binaries and headers before
  assuming any wire format or on-unit behavior.

## Emulator card testing mandate

Before writing or testing any card or USB payload on physical media in the car,
test it as far as possible in `emulator/g80emu`:

- **Use real OEM binaries and backup media**, not stub directories or toy data
  (for example, attach the real OEM navigation SD backup via `--sd` when
  testing navigation card / USB update flows).
- **Install required runtime stand-ins** (`gl-install`, `ibox-install`,
  `gps-install`, etc.) so real daemons and Qt/OpenGL apps (`AppNavi`, `AppGPS`,
  `DHAVN_MOSTManager`, etc.) actually start and run end-to-end.
- **Simulate hardware inputs at the driver/device boundary** (MICOM, CAN,
  serial GPS via kernel `/dev/ttyPCH1`, SD/USB media events) rather than
  bypassing real daemons with high-level IPC stubs in E2E tests.
- Document every new kernel module, shim, or host stand-in in
  [emulator/SHIMS.md](emulator/SHIMS.md) in the same change.

## Versions: launcher and shell

The Apps launcher (`L_VERSION` in `core/launcher/launcher.h`) and shell
(`SHELL_VERSION` in `core/shell/shell_core.h`) use **major.minor.patch**
numbering (owner, 2026-12-01). Advance the number of every component whose code
changed, in the same change, before you build a card:

- **patch**: a fix or a change nobody sees; **minor**: a new visible feature;
  **major**: a change to the shell/launcher protocol or anything an older card or
  unit cannot cope with.
- Raising a number resets the ones to its right. A component whose code did not
  change keeps its number.
- **`L_VERSION` is also the system number** (the `g80.core` package's version, what
  the car reports and what apps' `requires.core` name). Any change to what goes into
  the core package (the car's installer `core/install/`, the guide, `qm_patch.py`,
  the shell) raises it too, at least a patch. `tools/check_core_version.sh` (CI)
  catches a forgotten bump (spec 90 section 2).
- The installer's version gate compares these (a unit newer than the card is
  refused, equal versions with equal files = already installed), and the install
  card's start screen shows them, so a rebuild with changed code and an old
  number looks "already installed" to a person reading the screen.
- Rebuild the core package and the card after a bump (`g80card pack-core`, then
  `g80card install <card> --core <pkg> --arm install`, or the desktop installer)
  so the card's `manifest` carries the new numbers. `g80card/make_cartridge.sh`
  is only the frozen reference of the parity test (`G80_PARITY=1
  g80card/tests/parity.sh`), not a tool to build cards with.
