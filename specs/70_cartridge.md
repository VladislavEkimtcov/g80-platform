# Spec 70: cartridge model — one resident launcher, apps and their data on the card

Status: **implemented 2026-11-30** (all but §10), owner decisions of 2026-11-30 folded in, including the ones
taken while planning the rewrite (§11). Rewrites parts of `gopro.md` §6.3/§9/§11, spec 30 §4-5 and spec 60 (all
cards, `TREE` lines for apps, final screens). Spec 10 (shell) is unchanged.

Code: `apps/launcher/media.c` (+ `host.c`, `manifest.c`), `apps/install/AppUpgrade` (v4) + `guide.py`,
`apps/tools/make_cartridge.sh`. Tests: `apps/launcher/test.sh`, `apps/install/test_installer.sh`,
`apps/install/test_guide.py`, `apps/tools/test_cartridge.sh` (real OEM card files), `apps/tools/emulator_e2e.sh`.

## 1. Principle (owner, 2026-11-30)

* **Only the well-vetted homebrew launcher becomes resident** on the DIS: the shell (`/app/bin/AppXMData`,
  rootfs, all of spec 10's safety) plus the launcher (`/usr_data/g80/launcher/`).
* **Everything else lives on the card and runs from it**: code in `/g80apps/<id>/`, data in `/Documents/<id>/`.
  Nothing from the card is copied onto the unit. Pull the card and the homebrew is gone in seconds.
* **Apps write to the card, not the DIS.** Writing to the DIS is strongly discouraged, so a runaway byte stream
  can fill the card but never jam the DIS. An app that writes to the DIS anyway does so at its own risk;
  the launcher does not police it (see §7).
* **Controlled Jukebox storage exception (`/usr_data/g80/store/<app-id>/`).** Apps that explicitly manage
  user-requested persistent media on the internal SSD (for example, copying albums off the SD card so a
  smaller card can be used) may store entries under `/usr_data/g80/store/<app-id>/` using the SDK's
  `g80_jukebox` helpers (`specs/20_sdk.md` §10, `docs/70_jukebox_storage.md`). All writes there must be
  explicit and user-triggered, keep at least **2 GiB** free on `/usr_data` (above the OEM reserve), stage
  into `.tmp-*` with `fsync` before atomic `rename`, clean up `.tmp-*`/`.trash-*` orphans on startup, and
  stay outside `/usr_data/media/` so OEM indexers and Jukebox tile detection never see them. **Caveat:**
  OEM **Format Jukebox** and **Factory Reset** wipe all of `/usr_data/g80` (including `/usr_data/g80/store/`);
  data stored there is convenience storage, not a backup.
* The flagship apps (the games, the reader, CarPlay) were always card-centric and write almost nothing to
  the DIS; this model matches how they already work.
* Why: bricking the DIS is the risk that matters (the owner once bricked an iPod touch with a buggy resident
  daemon). Losing maps and apps while the card is out, and an app crashing when the card is pulled under it, are
  accepted. No per-file verification of apps; the SD streams map data, so it loads apps fast enough.
* The card is picked up right after boot (every excursion after the first). No start-up delay is designed for.
* **Persistence is the owner's business** (iPod Rockbox level): Hyundai's own map/firmware update rewrites the
  whole card, and keeping copies of `Documents/` is up to the owner. Nothing here backs up or protects card data.

## 2. One card: installer first, cartridge after

The same card (normally the OEM navigation card, which has the room) does every job. There are no separate
install / restore / stock / apps cards any more: `make_cartridge.sh --arm install|restore|stock` arms the
cartridge for one job, and the car's installer disarms it after that job (owner, 2026-11-30):

1. **Armed**: the card root holds our `AppUpgrade` + `.lge.upgrade.xml` (version + 1, so Update is offered)
   + `.ver`. The owner inserts it, presses Update, taps **Install Apps launcher** on the first screen (§4.4), and
   the guided installer installs the shell, the "Apps" label, the icon and the launcher (§4). Armed for
   `restore` it puts the factory files back; armed for `stock` it turns Apps off (spec 60 §1, unchanged actions).
2. **Disarm** on success: the installer puts back whatever was at the card root before it was armed (for the OEM
   card, the factory `AppUpgrade`, `.lge.upgrade.xml` and `.ver`), so our Update is no longer offered.
3. **Cartridge**: from then on the card is just the OEM card plus `/g80apps/` and `/Documents/`, and the
   apps work from the Apps tile.

The builder re-arms a card on the Mac when the launcher needs an update.

## 3. Card layout

```
<card root>/
  AppUpgrade  .lge.upgrade.xml  .ver        armed: ours; disarmed: the factory ones (OEM card) or absent
  IBOX.tar  essentials  Data/  ASR/  …      OEM files, never touched
  g80apps/
    .order.json                             optional custom tile order ({"order": ["id", ...]}; launcher 1.22.0)
    durak/  app.json  bin/durak  data/icon.png
    q20/    app.json  bin/q20    data/q20.db
    .installer/                             our installer payload + the stash (§4.3)
  Documents/                                the apps' playground; the rebuilder leaves it alone
    durak/  save.txt
    q20/    q20.db (learned rows)  reports/ …
```

* Media scanned: the SD card at `/navi` and **every mounted USB stick** (front and rear). USB sticks mount at
  `/rw_data/media/<port>/<label or volume id>` (`/media` is a symlink to `/rw_data/media`; take the mount points
  from `/proc/mounts`, never match `^/media/` there; `update-button-gate` memory, docs/06 §2). Order: `/navi`
  first, then USB in `/proc/mounts` order. An `id` found twice is listed once (first root wins), the second is a
  problem line on the launcher's Settings. Each app's `Documents/` is on the medium it was started from.
* Manifest rules: spec 30 §4, unchanged.
* FAT: `/navi` is mounted `vfat ro,fmask=0000` (measured), so every file is executable. ASCII names only
  (`codepage=cp949`). USB stick mount options, **measured in the emulator 2026-11-30** (factory media
  daemon, front port, FAT32 label `APPSUSB`): `/rw_data/media/front_usb/APPSUSB vfat
  rw,nosuid,nodev,relatime,uid=500,gid=500,fmask=0022,dmask=0077,codepage=cp437,iocharset=ascii,shortname=mixed,utf8`.
  So a stick is already rw and owned by meego (uid 500), not `noexec` (files 0755): apps run from it and the
  launcher needs no remount. For the car: confirm in the D4 excursion (§10). A stick mounted `noexec` would be a
  problem line on Settings; `Documents/` there still works.
* **A pulled card can stay mounted** (emulator 2026-11-30): `sd eject` with Durak open left `/navi` in
  `/proc/mounts` (rw), because the app's cwd and its open `stderr.log` keep the mount busy. The launcher therefore
  also treats a medium as gone when its block device leaves `/sys/class/block` (`mmcblk0p1`, `sdb1`, …).
* **The launcher removes such a dead mount** (launcher 1.9.3, 2026-12-22): `sudo -n /bin/umount -n -l <device>`, at
  once after it killed the card's apps, up to 3 tries at least 2 s apart. Left alone it keeps the old block device
  alive until the next start: the next card is then `mmcblk1`, which the factory udev rule (`mmcblk0p1` only) does not
  mount, the automounter mounts it later, and UISM sometimes misses the card's update (docs/37 H2). Rules: only the SD
  card's folder, only a card that had `g80apps/` or a running app, only when the device is gone. Always by device,
  never by folder: when a new card is already mounted over the dead mount, `umount` refuses (measured, util-linux
  2.20.1) instead of removing the new card; the dead one then goes when that card is pulled.

## 4. Installer (`AppUpgrade` on the armed card)

Keeps every rule of the checked installer (spec 60 §2: all checks before any write, verified factory backup
with the atomic `.g80new` copy, `--selftest` before the swap, pid lock, `/` rw only while writing, report
with `RESULT:`). Changes:

### 4.1 Payload
Shell + `.qm` label (en, es-na, fr-na) + icon (3 PNGs) + launcher only. No app trees, no `keep=save`.

### 4.2 Version reading (as on the magic card)

Rule as built (owner, 2026-11-30): the unit newer than the card is refused and the card stays armed; equal
versions **and** equal files is `ALREADY_INSTALLED` (disarm only); anything else installs (the hashes decide, so
a rebuild without a version bump still installs). The factory `AppXMData` is never run for `--version`:
only a file that carries the shell's greeting `hello g80shell/1` is asked (a file test; an unknown software
version has no factory hash to compare with, and any other binary would start a second app 25). On the 5 s
limit the probe itself is killed (`pkill -f '<exe> --version'`), not only its `su`.

* Head unit: `/etc/version.txt` must hold the `SUPPORTED` build (`DH.USA.SOP.10.031 2023-07-12 …`), else refuse,
  no change (as today).
* Already installed: read `/app/bin/AppXMData --version` and `/usr_data/g80/launcher/VERSION`. Same as the
  card's: write nothing, go straight to disarm (report `RESULT: ALREADY_INSTALLED`). Older: install. Newer on
  the unit than on the card: refuse, no change, and do **not** disarm (the card is stale; rebuild it).
* Card: `g80apps/.installer/STATE` records `armed` and the stash contents. A card without a valid stash is
  refused before any write (nothing to disarm to). As built, `STATE` holds `state armed|disarming|disarmed`,
  `action <a>`, `stash <name> <sha256>` (the card's own files) and `root <name> <sha256>` (ours).

### 4.3 Arming (Mac, `make_cartridge.sh --arm`) and disarming (car, installer)
* **Arm**: move the existing root `AppUpgrade`, `.lge.upgrade.xml`, `.ver` (if any) into
  `g80apps/.installer/stash/` and record their sha256 in `STATE`; write ours to the root. Refuse a card that is
  a magic card (`AppUpgrade.oem` or `g80mod/oem_stock` present): one card, one job.
* **Disarm** (installer, as root, after `INSTALLED` or `ALREADY_INSTALLED`): remount `/navi` rw, then one
  file per step, in this order, `sync` after each:
  1. `.lge.upgrade.xml` ← stash (OEM: the installed version, "same"),
  2. `.ver` ← stash,
  3. `AppUpgrade` ← stash **last**.
  **The card stays writable (installer v8, 2026-12-22):** the installer keeps its report open for writing until its
  end, so the kernel refuses a remount to read-only meanwhile. Before, the launcher could take the card away under a
  run that started while an app's service had it writable for a moment (§5); the run then lost its report and
  result, and changed nothing, or could stop inside the disarm. The launcher just tries again every 5 s.
  **Copy first (installer v7, 2026-12-20):** each step copies the stash file to `._g80w_<name>` beside its
  place, checks it against `STATE`, renames it over ours, checks it again, and only then deletes the stash
  copy. Nothing of the card's own is moved: a cross-folder rename on FAT is not atomic (a cut can leave two
  directory entries sharing one cluster chain, and a later write to either corrupts the other); a copy is
  independent. A cut before the rename leaves the temp file (a `._` name: every walk skips it, the next
  disarm or the desktop app removes it); a cut after it leaves the file both at the root and in the stash,
  which both the next disarm and a desktop re-arm accept (the stash copy is what `STATE` checks).
  Ours go to `g80apps/.installer/armed/` (copied there before step 1, and read back). A stash file whose hash does not match
  `STATE` stops the disarm before step 1 (report says "card left armed, rebuild it"; result code `<code>_armed`,
  closing line "Bring the card to the Mac."); the unit is installed either way.
* **Power cut inside the disarm (corrected 2026-11-30).** The earlier text said the next Update run finishes
  the disarm. That holds only for a cut before step 1: after step 1 the factory `.lge.upgrade.xml` is back, the
  version is "same", and the car **no longer offers Update**, so our installer cannot run again. The card still
  works as a cartridge, but its root is half restored (`STATE disarming`). Owner decision: accept and document;
  the guide keeps **"Installing - do not turn off the car"** on screen until the disarm is complete, and only then
  says "Apps is installed". The Mac repairs a half-disarmed card: `make_cartridge.sh` warns about it, and
  `--arm` re-arms it (a stashed file already back at the root goes back into the stash first). The installer
  itself finishes a cut-off disarm whenever it does run again (host-tested for cuts after each step).
* For a card that had nothing at the root, disarm just moves ours away (Update is then not offered).
* Disarmed OEM card: Update offers the factory package at the same version, which is the card's factory state.
  Running it reflashes stock, which is a way back to stock, not a brick (`gopro.md` §4.2).

### 4.4 Guided screens (AGENTS.md rules, `apps/install/guide.py`)
* **Start screen (owner, 2026-11-30): no countdown that starts the install by itself.** The install card first
  asks "Install the Apps launcher on this car?" with two big touch buttons, **Install Apps launcher** and
  **Cancel** (`x15_ask.py`, as the CarPlay card's start screen, with its live countdown, 30 s = 4 s reading + 26
  s). The installer runs only after Install. Cancel or no tap: `Cancelled - nothing was changed`, the card stays
  armed (Update is offered again), the guide log goes to `g80probe/cancel_<stamp>/` on the card. An installer
  that starts without the guide (no screen, so nobody confirmed) refuses an install (`noscreen`).
* **Version block on the start screen** (below the buttons, above the countdown; `guide.VER_TEXTS`,
  `VersionStatus`, via the optional `status_fn` of `x15_ask.main`, which the CarPlay card does not pass):
  `On car:  launcher 1.1.0   shell 1.0` / `On card: launcher 1.1.1   shell 1.0`, plus one hint that mirrors
  the §4.2 gate: `Car is newer - Install changes nothing`, `Same versions - already installed`, `Install will
  update the car`, or `Card version unknown - Install changes nothing` (no hint for a first install). Unit
  launcher = first line of `/usr_data/g80/launcher/VERSION`; unit shell = `/app/bin/AppXMData --version` as
  meego, 5 s limit, in the background (`checking` until then), never run when its sha256 matches a FACTORY
  line (`none`) or when it does not carry `hello g80shell/1` (`unknown`). `none` = not installed, `unknown` = no
  answer / no VERSION line. The installer still decides; the block only tells.
* Then as spec 60 §4: `Installing - do not turn off the car` (installer **and** disarm) → `Launcher installed! Enjoy!` (6 s, dismisses itself; no
  tap step: nothing is asked of the owner) → closing line `Leave the card in.` (job done, card disarmed) or
  `Bring the card to the Mac.` (refused, failed, card left armed). Unit newer: `This car has a newer Apps` →
  `Nothing was changed`. AGENTS.md no longer fixes the closing wording (owner, 2026-11-30).
* **Restart (owner, 2026-12-01).** The home screen (`AppHomeMenu`) reads its icons and labels once at start: after
  an install that replaced the Apps icon, the tile kept the old picture until the next start (emulator,
  2026-12-01; a SIGTERM to `AppHomeMenu` was relaunched by UISM but left the screen black until HOME). So an
  install or restore that **replaced a FILE target** (status `restart=1`, `RESTART` next to the report; not for
  `already`, a refused run, a tree-only update, stock, or a card left armed) ends with: closing line `Leave the
  card in.` → `Restarting - wait one minute` (Step N of N, sub-line `The screen goes dark, then comes back.`,
  6 s) → the guide writes `restart.txt` (its log) into the report folder, syncs, and sends the factory
  updater's reset: `com.lge.car.micom /System com.lge.car.micom.system.LgeDBus_ResetHWPeripheral [0,0]` on the
  session bus as meego (DHAVN_Upgrade `src/util/reboot.cpp` `dbusReset`; MOSTManager's reset timer sends the same
  call; on the wire MICOM request `0164 00 00`). It then waits up to 60 s on the same screen. Still running
  after that, or the call could not be sent: `Restart the car to finish` (6 s) and `guide.txt` says
  `restart=not_done` / `failed`. The installer reports record `boot id` and `uptime`, so the next card run
  shows whether the unit restarted. The app 25 live swap stays: Apps works even if the restart never happens.

## 5. Launcher changes

* **Discovery**: scan the media roots on every shell `fg` and, while the grid is up, re-read `/proc/mounts`
  every 2 s; rescan when the set changes. No card: only Settings plus the line "Insert the apps card".
* **The card is writable while apps run, automatically** (owner: "like no big deal"). Apps do nothing
  special and declare nothing: before the launcher starts any app it makes sure that app's medium is mounted rw
  (`sudo -n /bin/mount -n -o remount,rw <root>`; meego may run `/bin/mount` under the factory sudoers), and
  creates `Documents/<id>/`. A medium stays rw while any app from it is running or stopped in the background;
  when the last one ends (or the card is pulled) the launcher `sync`s and remounts ro, retrying every 5 s on
  `EBUSY`. A failed remount is logged and the app starts anyway (its writes fail, no dialog). Media already
  mounted rw (USB?) are left as they are. Apps are encouraged (not required) to save with temp + `fsync` +
  `rename` (SDK `g80_save_atomic`).
* UISM remounts `/navi` itself around a factory update (docs/13 §8: `remount,rw /navi`, `umount /navi`). The
  launcher re-reads the mount state before each change and never fights it: if `/navi` is ro while an app runs,
  it remounts it again once, logs, and leaves it.
* **App environment**: cwd = `/g80apps/<id>/`; `G80_APP_DIR` = that; `G80_DATA_DIR` = `<root>/Documents/<id>/`
  (created by the launcher inside the window); `HOME` and `TMPDIR` = `G80_DATA_DIR` (so stray `~` and temp
  writes land on the card; `/tmp` is RAM).
* **App stderr to the card, not the DIS**: today `host.c:216` writes each app's stderr to
  `/usr_data/g80/log/app-<id>.err` with no size cap, which is exactly the runaway stream this model forbids. New:
  `G80_DATA_DIR/stderr.log` (else `/dev/null`); the launcher caps it (truncates at 1 MB).
* **The launcher's own writes stay on the DIS and are bounded**: `launcher.log` (1 MB rotate, as the shell's),
  `state/launcher.json` (< 4 KB). These must work with no card.
* **Card pulled**: when the medium leaves `/proc/mounts`, SIGKILL every app started from it (including the stopped
  background ones), drop the rw refcount, back to the grid, toast "Apps card removed", and remove a dead mount (§3). An app killed by SIGBUS
  first is reaped as a crash (today's path).
* `save/` under the app folder (`host.c:156`) is removed; the SDK's `g80_save_path()` returns
  `G80_DATA_DIR/<file>`.

## 6. Builder `apps/tools/make_cartridge.sh <card root> [--arm install|restore|stock] [--no-build] [--no-eject]`

`g80cp_off` at the card root (the kill switch) is written by `--arm stock` and removed only by `--arm install`
or `--arm restore`; a plain rebuild (no `--arm`) keeps it (docs/37 H4).

The installer (`AppUpgrade`) picks its card from the same media: `/navi`, then the USB mount points (read line
by line from `/proc/mounts`, `\040` unescaped: a stick labelled `NO NAME`). The first card whose STATE is
`armed` (or `disarming`) wins, so a disarmed Apps card left in `/navi` never hides an armed stick; a card that
is not armed is taken only when there is no armed one (its checks then say why it is refused). The guide hands
its pick to the installer it runs (`G80CP_SRC_MP`) (docs/37 H3).

* Builds every `apps/<id>/` with a `build.sh` and an `app.json` (no hard-coded list); a failed build is skipped
  with a loud warning.
* Replaces `g80apps/` as a whole (`g80apps.new` → swap), carrying `g80apps/.installer/stash/` across unchanged.
  **Never touches `Documents/`** or any OEM file.
* `--arm`: also builds the installer payload (shell, label, icon, launcher, with the host checks of spec 60 §6)
  and arms the card (§4.3).
* Physical card: then the AGENTS.md eject steps (`sync`, `diff -rq` of `g80apps/`, `cd /`, `diskutil eject`, confirm).

## 7. Trust (accepted)

Any card with a `g80apps/` folder runs code as `meego`. meego has passwordless `sudo /bin/cp` and
`sudo /bin/mount`, and can run any script as root through `sudo /tmp/AppUpgrade` (§10), so an app can write
anywhere, the DIS included, if it decides to. That is the app's own
risk, by the owner's decision. The launcher and SDK use `sudo` only for the §5 remount, and the SDK offers no
helper for writing to the DIS.

## 8. Tests

* Installer host tests (`G80_ROOT`): arm → install → disarm; `ALREADY_INSTALLED` → disarm only; unit newer than
  card → refuse and stay armed; a power cut after each disarm step (1, 2, 3) → the next run finishes; stash hash
  mismatch → installed, card left armed; magic card refused by `--arm`.
* Launcher host tests: SD + USB roots, duplicate id, rw refcount with two apps, `EBUSY` retry, card pulled
  with one app in front and one stopped (both killed, rw dropped, launcher alive), stderr cap, env vars.
* Emulator E2E (instance 1, `--sd` = an image of the **real OEM navigation card backup**
  `oem_sd_card_backup_20261120` + `g80apps/`, per AGENTS.md), unattended:
  armed card → Update → installed → disarmed (the factory `.lge.upgrade.xml` back at the root, Update shows the
  factory version) → tile → Durak from the card → save lands in `Documents/durak/` → `sd eject` mid-game → grid,
  shell and launcher alive, Settings reachable → `sd insert` → the game resumes from the save → AppNavi still
  finds its maps → `usb plug` a stick with `g80apps/` → its apps appear, `Documents/` lands on the stick →
  reboot → Apps works with the disarmed card → **D7**: Update offers the factory package from the disarmed card
  and UISM accepts its `.ver` (read UISM's log; do not run the factory update).

## 9. Decided / open

| | |
|---|---|
| **D1 decided** | App data on the card in `<medium>/Documents/<id>/`; the rebuilder leaves it alone; DIS writes discouraged, at the app's own risk |
| **D2 decided** | SD card and every USB stick are scanned (§3) |
| **D3 decided** | CarPlay is a cartridge app like the games and the reader |
| **D4 open** | apps run as `meego`, today's card apps run as root under Update: the excursion of §10 decides. Worst case CarPlay keeps the Update route (excursion 15 card); best case meego does it all |
| **D5 decided** | no protection of card data: Hyundai's update rewrites the whole card; backups of `Documents/` are the owner's business (Rockbox level) |
| **D6 decided** | AGENTS.md no longer fixes a card's closing line; this card says to leave it in |
| **D7 test** | does UISM accept the `.ver` of a disarmed card (factory file restored byte for byte)? Checked by the emulator E2E (§8); no design change expected |
| **D8 decided** | restore and stock are cartridge jobs too (`--arm restore|stock`); the `g80cp/` cards and `make_cards.sh` are gone |
| **D9 decided** | half disarm (power cut after disarm step 1): accepted, documented (§4.3); the guide says "do not turn off the car" until the disarm is done |
| **D10 decided** | the install card starts with Install Apps launcher / Cancel, not a countdown (§4.4) |
| **Writes decided** | the launcher remounts the card rw automatically while apps run; apps need no flag or call (§5) |

## 10. D4: proposed excursion "meego can" (to be written by another agent)

**Question.** Can the launcher (running as `meego`, as UISM's child app 25) do everything today's card apps do
as root, so CarPlay and the Python games run from the Apps tile without the Update route?

**What is already known (factory files, emulator 2026-11-30).** meego is in groups `video`, `audio`,
`dialout`. Factory sudoers (`rootfs/etc/sudoers`) gives meego passwordless `sudo` for `/bin/mount`,
`/bin/umount`, `/sbin/ifconfig`, `/bin/cp`, `/bin/date`, `/sbin/hwclock`, `/tmp/AppUpgrade` and
`/app/bin/AppUpgrade` (with `SETENV`, and `!requiretty` for meego). In the emulator: `/dev/input/event*` and the
MICOM key devices are `crw-rw---- root:video` or `meego:video` (readable, grab untested), `/dev/uinput` is
`meego:meego 0640`, `/dev/bus/usb/*` is meego-owned.

**Escalation already possible.** `sudo cp <script> /tmp/AppUpgrade; sudo -E -n /tmp/AppUpgrade` runs any script
as root. This is the factory updater path (UISM does exactly this) and it is how the worst case is avoided
without the Update button: the launcher could start a root helper for CarPlay this way. It still has to be measured
on the car (does it collide with an UISM update in progress? does the root child keep the X display and the
session bus?), and the spec 70 rule "the launcher uses sudo only for the remount" would need an exception.

**To measure on the car** (as `meego`, from a process started the way the launcher starts apps; each item
records `ok` / `denied <errno>` and never changes the car's state except where marked):
1. the role switch: write access to the `otg_mode` sysfs files (`carplay/hu/roleswitch.py` globs), `/dev/mfd-iap2`,
   `/dev/ttyIAP2*`; the full role switch only with the iPhone plugged in, as excursion 15 does it, then back to host;
2. `sudo -n /sbin/ifconfig ncm0 up` and reading `/sys/class/net/ncm0/*`;
3. `EVIOCGRAB` on the MICOM buttons and encoders while UISM holds them, and release (x15_keys.py);
4. `/dev/uinput` create/destroy (fake_micom.py);
5. the video path CarPlay uses (decoder devices, MIX overlay) opened as meego;
6. `sudo -n /bin/mount -n -o remount,rw /navi` and back (spec 70 §5), and the mount options of a USB stick;
7. the root-helper route above: `sudo cp` + `sudo -E -n /tmp/AppUpgrade` from the launcher context, with
   `DISPLAY` and `DBUS_SESSION_BUS_ADDRESS` kept;
8. anything else today's cards do as root, found by grepping `tools/excursion15/`, `carplay/hu/`, `games/` for
   `/sys/`, `/dev/`, `ioctl`, `mount`, `ifconfig`.

**Outcomes.** All of 1-5 ok → CarPlay runs as meego (best case). Some denied but 7 works → CarPlay starts a root
helper through `/tmp/AppUpgrade` (spec change: an allowed sudo use; **built this way**, spec 80 §4.1:
the CarPlay app uses route 7 regardless, so item 7 is the one that decides). 7 does not work → CarPlay stays on the
Update route (worst case); the launcher's CarPlay tile only says "use the CarPlay card".

**Form.** A guided card per AGENTS.md (one instruction at a time, timed, detects actions, unattended run ends
safely with a full report). First as far as possible in the emulator (instance 1; real devices it lacks are
reported `n/a`, not `ok`). Gets the three-line pointer in `human_excursion.md` and its number there.

## 11. Rewrite notes (2026-11-30)

* The launcher's mount hooks for host tests: `G80_MOUNTS` (a file in `/proc/mounts` format), `G80_MEDIA_ROOTS`
  (colon-separated mount points that count as media, the first is the SD card), `G80_MOUNT_CMD` (run as
  `<cmd> remount,rw|ro <root>` instead of `sudo -n /bin/mount -n -o …`). Helpers are children like apps: forked,
  reaped on SIGCHLD, killed after 3 s (rw) / 10 s (ro); an open waits at most 3 s for its medium.
* `launcher.log` logs every scan (`scan: <n> media, <n> apps ( <ids> ), <n> problems`) and every remount.
* The installer's report folder stays `g80probe/<action>_<stamp>/` on the card; the factory backup and state
  stay in `/app/g80cp/` on the unit (spec 60 §2).
* Not migrated: a unit installed by the old cards keeps a stale `/usr_data/g80/apps/` (only emulator overlays
  ever had one); the launcher ignores it.
