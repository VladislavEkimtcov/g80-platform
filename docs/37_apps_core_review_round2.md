# DIS Apps Cartridge Core — Round 2 Firmware Code Review

Deep pre-car review of the core Apps cartridge trio—**installer & cartridge tooling** (`apps/install/`, `apps/tools/`), **shell** (`apps/shell/`), and **launcher + core SDK runtime** (`apps/launcher/`, `apps/sdk/`)—audited against the unpacked OEM head-unit rootfs (`~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs/`). Add-on apps (`q20`, `durak`, `carplay`) are excluded.

This builds directly on [35_apps_review_followups.md](file://~/g80_retromod/docs/35_apps_review_followups.md) and [STATUS.md](file://~/g80_retromod/apps/STATUS.md): items marked Fixed or Refuted in Round 1 are not re-reported. Findings below are grouped into **New Round-2 Findings** and **Round-1 Open/Unproven Items Verified Against OEM Firmware**, plus **Verified-Safe / Non-Issues**.

---

## Executive Summary — Will It Break on the Car?

1. **System popups while in Apps (`EVT_SHOW_POPUP` / `EVT_HIDE_POPUP`) are silently dropped and latch UISM's `SAME POPUP` suppressor (High / UX + OS state hazard).** Neither `apps/shell` nor `apps/launcher` handles popups or sends `EVT_POPUP_RESPONSE`; `PopupHelper` keeps the unacknowledged popup state latched until cleared or replaced.
2. **Pulling `/navi` SD while an app is running leaves `/navi` permanently stale-mounted as `rw` and can strand OEM Navigation (High).** `apps/launcher` kills the running app after `20-sdcard.rules` (`umount /dev/mmcblk0p1`) already failed `EBUSY`, and never retries `umount /navi`. Re-insertion hits the stale mount or gets assigned `mmcblk1p1`, which `20-sdcard.rules` ignores.
3. **USB restore/install sticks break silently in two common real-world cases (Critical/High):**
   - `AppUpgrade` breaks on any USB volume label with spaces (missing `/proc/mounts` `\040` unescaping + unquoted word splitting), and `guide.py` runs unquoted `remount,ro` on `/rw_data/media/...`.
   - `AppUpgrade` always probes `/navi` before USB and `guide.py` passes `-SD`, so a disarmed Apps SD card in `/navi` causes an armed USB restore/install stick to fail with `"disarmed"`.
4. **F4.1 / F4.2 (`LgeDBus_MainImageUpgrade` / `EVT_RESPONSE_UPGRADE_CANCEL`) are safe from the feared MICOM/UISM lock, but invert into a mid-flash preemption gap (Medium/High).** OEM disassembly/source proves `m_UpgradeInProgess` and `LgeDBus_MainImageUpgrade` are NOT armed by our replacement `/navi/AppUpgrade`—so exiting cleanly won't wedge Reverse Camera—but Reverse Gear, phone/USB popups, and hard keys CAN interrupt `AppUpgrade`/`guide.py` mid-flash.
5. **Two silent footguns in installer self-checks & rollback (Medium):** `shell_main.c` `selftest()` prints `"selftest ok"` and exits `0` even if `dlopen("libX11.so.6")` fails; `AppUpgrade` `ACTION=restore` leaves partial `/app` writes unrolled-back on mid-list failure.
6. **Card tooling footgun (`make_cartridge.sh:251`, High):** running `make_cartridge.sh <card>` without `--arm` (e.g. rebuilding apps onto a stock-mode card) silently deletes `g80cp_off`, re-enabling Apps on next boot.

---

## 1. Critical & High Findings (New + Sharpened from Firmware)

### H1. System popups dropped & `PopupHelper` `SAME POPUP` state latched [New / Integration]

- **Cartridge code:**
  - [shell_core.c](file://~/g80_retromod/apps/shell/shell_core.c#L492-L531): `shell_on_event()` only decodes `EVT_LANGUAGE_CHANGED`, `EVT_REQUEST_FG`, `EVT_REQUEST_BG`, `EVT_REQUEST_PRE_FG`, `EVT_REQUEST_APP_EXIT`, and key IDs; every other direct event sent to `SHELL_APP_ID` (`25`) is forwarded over the pipe as `ev <id> <src> <cmd> <hex>` (line 529).
  - [launcher.c](file://~/g80_retromod/apps/launcher/launcher.c#L252-L253): `case SH_EV: break;` discards all parsed `ev` messages ([shellproto.c](file://~/g80_retromod/apps/launcher/shellproto.c#L235)).
- **OEM firmware behavior:**
  - In `DHAVN_AppFramework_Def.h` (lines 256–261, 567) and OEM `XMDataAppEngine`, `app25` handles **`EVT_SHOW_POPUP` (`9`)**, **`EVT_HIDE_POPUP` (`10`)**, and replies with **`EVT_POPUP_RESPONSE` (`128`)**.
  - Disassembly of `/app/bin/UIStateManagerDaemon`:
    - `PopupHelper::PostPopupEventToTopApp` (`0x81825c7..0x818265b`) sends `EVT_SHOW_POPUP` **only to the active top app** (`app25` when Apps is foreground).
    - `PopupHelper::ShowPopupWithButtons` (`0x8182ac1..0x8183659`) records active popup info (`0x4(%ebx)..0x18(%ebx)`, screen `1` at `0x8(%ebx)`). Before displaying again (`0x8182fc9..0x81830ae`), it logs **`SAME POPUP`** (`0x8242593`) and **suppresses sending `EVT_SHOW_POPUP`** until cleared by `ClearPrevPopUpInfo` (`0x81892d2..0x8189399`, called on `EVT_POPUP_RESPONSE` / reset) or `ClosePopupInternal` (`0x81874b0`, `0x8242379`).
    - Triggered while Apps is foreground by events such as USB insertion upgrade notification (`OnHandleUsbMountedAfterSearch` `0x80d8a5a` -> `0x8184f68`), battery low, or system alerts targeting the top app.
- **Impact:** System popups shown while the user is in Apps are completely invisible and un-dismissible, and UISM suppresses repeat prompts (`SAME POPUP`) until another popup/close clears the latched state.

### H2. Pulling `/navi` SD while an app runs leaves `/navi` stale-mounted `rw` & can strand OEM Navigation [Round-1 F2.4 verified against OEM udev]

- **OEM udev & mount configuration (verified):**
  - `/etc/udev/rules.d/20-sdcard.rules`:
    ```text
    KERNEL=="mmcblk0p1", ACTION=="add",  RUN+="/bin/mount /dev/mmcblk0p1"
    KERNEL=="mmcblk0p1", ACTION=="remove",  RUN+="/bin/umount /dev/mmcblk0p1"
    ```
  - `/etc/fstab`: `/dev/mmcblk0p1 /navi vfat defaults,ro,fmask=000,umask=000,codepage=949,iocharset=euc-kr 0 0`
- **Cartridge code:**
  - [host.c](file://~/g80_retromod/apps/launcher/host.c#L187-L189), [host.c](file://~/g80_retromod/apps/launcher/host.c#L263-L265): every spawned app holds **two** open kernel references on `<root>`: `chdir(m->dir)` and open `stdout`/`stderr` (`<root>/Documents/<id>/stderr.log`).
  - [media.c](file://~/g80_retromod/apps/launcher/media.c#L117-L139), [media.c](file://~/g80_retromod/apps/launcher/media.c#L438-L456): `media_poll()` (every 2 s) checks `/sys/class/block/<name>` (`dev_present()`) and calls `host_kill_root` when the card vanishes.
- **Gap:** When the owner pulls the SD card while an app on `/navi` is open, udev's `ACTION=="remove"` runs `/bin/umount /dev/mmcblk0p1` immediately—before `media_poll()` runs—so `umount` fails with `EBUSY`. After `g80launcher` finally kills the app, **`media.c` never attempts `/bin/umount /navi`**. `/navi` stays stale-mounted (`rw` over a dead block device) in `/proc/mounts`. Re-inserting the SD card either leaves the stale mount in place or causes the kernel to assign `/dev/mmcblk1p1`, which `20-sdcard.rules` ignores—breaking both Apps and OEM Navigation until reboot.

### H3. Installer discovery, USB volume spaces, and `/navi` vs USB precedence [New]

Three interrelated bugs in [AppUpgrade](file://~/g80_retromod/apps/install/AppUpgrade) and [guide.py](file://~/g80_retromod/apps/install/guide.py) make USB-based install/restore fragile on real drives:

1. **USB volume labels with spaces fail card discovery & stay `rw`:**
   - [AppUpgrade](file://~/g80_retromod/apps/install/AppUpgrade#L107-L109):
     ```bash
     for mp in /navi $(awk '$2 ~ /^\/rw_data\/media\// || $2 ~ /^\/media\// {print $2}' "$MOUNTS" 2>/dev/null); do
         [ -f "$R$mp/g80apps/.installer/manifest" ] && { SRC=$R$mp; SRC_MP=$mp; break; }
     done
     ```
     `/proc/mounts` escapes spaces as `\040` (which [media.c](file://~/g80_retromod/apps/launcher/media.c#L63-L64) explicitly unescapes, but `AppUpgrade` does not), and `$(awk ...)` performs unquoted word-splitting. `mount_opts()` (`awk -v m="$1" '$2==m'`, [AppUpgrade](file://~/g80_retromod/apps/install/AppUpgrade#L138)) also compares unescaped vs escaped strings.
   - Similarly, [guide.py](file://~/g80_retromod/apps/install/guide.py#L830) quotes `'%s'` on `remount,rw`, whereas lines [677](file://~/g80_retromod/apps/install/guide.py#L677), [792](file://~/g80_retromod/apps/install/guide.py#L792), and [804](file://~/g80_retromod/apps/install/guide.py#L804) execute unquoted `mount -n -o remount,ro %s 2>/dev/null`.
2. **Disarmed SD card in `/navi` shadows an armed USB stick:**
   - [AppUpgrade](file://~/g80_retromod/apps/install/AppUpgrade#L107-L109) always checks `/navi` before `/rw_data/media/*`, ignoring `$1` (`-SD` vs `-USB`), and [guide.py](file://~/g80_retromod/apps/install/guide.py#L639) hardcodes `'-SD'` when invoking `AppUpgrade`.
   - Because a disarmed SD card retains `/navi/g80apps/.installer/manifest` and `STATE` = `disarmed` ([make_cartridge.sh](file://~/g80_retromod/apps/tools/make_cartridge.sh#L194-L198)), inserting an armed USB stick (for update or factory restore) while the disarmed SD card sits in `/navi` causes `AppUpgrade` to select `/navi` and refuse with `"disarmed"`.

### H4. `make_cartridge.sh` bare runs silently delete `g80cp_off` [New]

- [make_cartridge.sh](file://~/g80_retromod/apps/tools/make_cartridge.sh#L251):
  ```bash
  if [ "$ARM" != stock ] && [ -e "$ROOT/g80cp_off" ]; then rm -f "$ROOT/g80cp_off"; ...
  ```
- When updating or repackaging apps on an existing card without passing `--arm` (`ARM=""`), `"$ARM" != stock` evaluates true and silently removes `$ROOT/g80cp_off`, re-enabling Apps on a card intentionally switched to stock (`--arm stock`). Only `--arm install` or `--arm restore` should delete `g80cp_off`.

### H5. Grandchildren outlive `host_close` / `media_unref` (`EBUSY` on `remount,ro`) [New]

- [host.c](file://~/g80_retromod/apps/launcher/host.c#L242-L247), [host.c](file://~/g80_retromod/apps/launcher/host.c#L570-L596): `host_spawn()` puts each app in its own process group (`setpgid(0, 0)`) and sets `PR_SET_PDEATHSIG(SIGKILL)` only on the direct child (`pid`, triggered if `g80launcher` dies).
- `host_reap()` clears `c->used = 0` and calls `media_unref(c->root)` immediately when `pid` exits, **without killing `-pid`**. `SIGKILL` to `-pid` only runs in `host_close_impl()` if the 4 s kill timer fires before `pid` exits.
- **Impact:** Any hosted app that forks a helper or runs a child process and then exits cleanly (or crashes) leaves orphaned grandchildren in `-pid` holding `cwd` and open `stderr.log` FDs on `<root>`, while `media_unref()` sees `refs == 0` and fails `mount -n -o remount,ro` with `EBUSY`.

### H6. Korean locale broken end-to-end across tooling, shell, and UI [Round-1 F12 sharpened with OEM rootfs]

- **OEM rootfs (verified):** USA/NA `DHAVN_AppSettings` supports Korean (`LANGUAGE_KO = 2` in `DHAVN_AppFramework_Def.h:98-124`), and the shipped rootfs includes `DHAVN_AppHomeScreen_ko.qm` with `4932 ctx='main' src='STR_HOME_XMDATA' tr='SiriusXM 데이터'`.
- **Cartridge gaps:**
  1. [make_cartridge.sh](file://~/g80_retromod/apps/tools/make_cartridge.sh#L146-L148) patches only `en`, `es-na`, `fr-na`, leaving `DHAVN_AppHomeScreen_ko.qm` unpatched (`SiriusXM 데이터` stays visible on Home in Korean mode) and omitting it from [known_versions.txt](file://~/g80_retromod/apps/install/known_versions.txt).
  2. [shell_core.c](file://~/g80_retromod/apps/shell/shell_core.c#L115-L123) `shell_lang_code()` maps only `12->ru`, `8/21->fr`, `11/22->es`, falling back to `"en"` for `LANGUAGE_KO` (`2`).
  3. [launcher.c](file://~/g80_retromod/apps/launcher/launcher.c#L248-L251) `SH_LANG` updates `G.lang` and forwards to apps without calling `request_redraw()`, and [ui.c](file://~/g80_retromod/apps/launcher/ui.c) chrome strings are English-only.

---

## 2. Medium Findings (Installer, Shell, Launcher & OEM Interaction)

### M1. `selftest()` prints `"selftest ok"` and exits `0` even if `libX11.so.6` fails to load [New]

- [shell_main.c](file://~/g80_retromod/apps/shell/shell_main.c#L887-L897):
  ```c
  void *x = dlopen("libX11.so.6", RTLD_NOW);
  ...
  printf("g80shell %s selftest ok\n", SHELL_VERSION);
  ...
  if (x) printf("dlopen libX11.so.6: ok\n");
  else printf("dlopen libX11.so.6: FAILED (%s)\n", dlerror());
  return 0;
  ```
- [AppUpgrade](file://~/g80_retromod/apps/install/AppUpgrade#L362): checks `[ $rc = 0 ] && grep -q 'selftest ok' "$log"`.
- **Impact:** A broken `libX11.so.6` still passes the pre-swap `run_selftest` gate and gets written over `/app/bin/AppXMData` (and `dlsym` for `XFUNCS` is not checked either).

### M2. `ACTION=restore` lacks rollback on partial failure and orders `root_ro` before `live_swap` [New]

- [AppUpgrade](file://~/g80_retromod/apps/install/AppUpgrade#L950-L976):
  - Loops over `FILE` targets restoring backups, setting `OK=0` on failure without invoking `restore_list` on earlier targets in `DONE_LIST`. If `/app/bin/AppXMData` succeeds and a later `.qm`/`.png` fails, `/app` is left with mixed factory/patched files and `live_swap factory` is skipped (lines 964–975).
  - Line `969` calls `root_ro` **before** `live_swap factory` (`970`), while the running `apps/shell` still maps the overwritten `/app/bin/AppXMData` (only masked because `finish()` retries `root_ro` at line `187`).

### M3. `AppUpgrade` `XAUTHORITY` fallback vs OEM `uxlaunch` & `live_swap` env stripping [New]

- [AppUpgrade](file://~/g80_retromod/apps/install/AppUpgrade#L124-L126): falls back to `/home/meego/.Xauthority` if `XAUTHORITY` is unset. Verification of `/usr/sbin/uxlaunch` shows OEM X auth cookies are created under `/var/run/uxlaunch` (`%s/Xauth-%s-XXXXXX`), not `/home/meego/.Xauthority`. If UISM's environment ever lacks `XAUTHORITY`, `guide.py` cannot open `:0`.
- [AppUpgrade](file://~/g80_retromod/apps/install/AppUpgrade#L754): `live_swap`'s direct-launch fallback keeps only `DISPLAY|XAUTHORITY|DBUS_SESSION_BUS_ADDRESS|PATH|HOME` from UISM's environment when respawning OEM `AppXMData` (dropping locale/Qt variables; note `/etc/ld.so.conf` includes `/app/lib`, so `AppXMData`'s `/app/lib` `NEEDED` libraries still resolve).

### M4. F4.1/F4.2 resolved: UISM & MICOM stay unlocked during install/restore, exposing mid-flash preemption [Round-1 F4.1/F4.2 resolved]

- **OEM proof:**
  - `DHAVN_Upgrade/src/main.cpp:174` -> `UpdatePreparation::sendUpdateInfoToMicom()` (`updatepreparation.cpp:27-46`) sends `com.lge.car.micom /System com.lge.car.micom.system.LgeDBus_MainImageUpgrade(0x01)` from **OEM `AppUpgrade` itself** (`Reboot::dbusReset()` at `reboot.cpp:118-125` sends `0x00`), never from `UIStateManagerDaemon`.
  - `UIStateManagerDaemon` sets `m_UpgradeInProgess` (`0x167a`, `SetUpgradeInProgess` `0x806a690`) at only **one** place in `RegisterApp` (`0x80b477a` `cmpl $0x13, 0x10(%ebp)` -> `0x80b478b`, triggered when `APP_UPGRADE = 19` registers on AppFramework; cleared on `EVT_RESPONSE_UPGRADE_CANCEL` at `0x80aeebb`).
  - Because `apps/install/AppUpgrade` (`guide.py`) never registers `APP_UPGRADE` (19) on AppFramework, **`m_UpgradeInProgess` (`0x167a`) and `LgeDBus_MainImageUpgrade` are never set**.
- **Consequences (good & bad):**
  - Exiting `guide.py` without sending `EVT_RESPONSE_UPGRADE_CANCEL` (`DHAVN_Upgrade/src/uish_interface/update_app_engine.cpp:69`) will **NOT** lock UISM into permanent upgrade mode or keep `OnHandleRearGearRemoved` (`0x80fad50`) disabled.
  - Conversely, **UISM remains un-locked during our install/restore**: shifting into Reverse (`OnHandleRearGearEngaged` `0x811002a` -> `AppCamera`), USB prompts (`0x80d89d4` checks `0x167a`), or hard-key switches (`HOME`, `RADIO`, etc.) can still cover or preempt `guide.py` while flashing `/app` or writing `/navi`. Additionally, `StartUpdateApp` (`0x811e968`) sets `FrontDisplayStateEngine+0x64 = 1` on launch without a matching `EVT_RESPONSE_UPGRADE_CANCEL` cleanup on exit.

### M5. Missing `LgeDBus_TouchCleanup` + leaked `ptr_down`/`pdown` across `SH_BG` [New]

- **OEM behavior:** `AppEngineQML.cpp` (lines 630, 740, 751, 786, 791) and `AppEngineBase.cpp` (`1926`) call `com.lge.car.micom /Dtc com.lge.car.micom.dtc.LgeDBus_TouchCleanup` (`dtc.cpp:32`) on `EVT_REQUEST_FG`, `EVT_SHOW_POPUP`, `EVT_CLONE_NOTIFICATION`, `EVT_POWER_STATE_NORMAL_OFF`, and `EVT_POWER_STATE_LOGIC_OFF` to clear MICOM touch state.
- **Cartridge gaps:**
  - Neither `apps/shell` nor `apps/launcher` calls `LgeDBus_TouchCleanup`.
  - [win_x11.c](file://~/g80_retromod/apps/launcher/win_x11.c#L186) does not select `LeaveNotify` or `FocusChangeMask`, and `launcher.c` `SH_BG` (`240-244`) never clears `G.ptr_down` or `G.ptr_pressed` (`ui.c:772-789`). Similarly, [g80app.c](file://~/g80_retromod/apps/sdk/g80app.c#L464-L502) `go_bg()` never resets `a->pdown = 0`.
- **Impact:** Switching away (`HOME`, Reverse Camera, popup) while touching the screen leaves pressed tile/button highlight stuck and can misdetect drag/release upon returning.

### M6. `host_timers()` 100 ms window can leave `"Starting <app>..."` stuck forever [New]

- [host.c](file://~/g80_retromod/apps/launcher/host.c#L612-L615):
  ```c
  if (!a->ready) {
      if (now < a->t_open + 5000) NEXT(a->t_open + 5000);
      else if (now < a->t_open + 5100) request_redraw(); /* drop the overlay */
  }
  ```
- [ui.c](file://~/g80_retromod/apps/launcher/ui.c#L496) stops drawing `"Starting ..."` at `t_open + 5000`. If the event loop wakes at `t_open + 5101 ms` or later, `now < a->t_open + 5100` is false and `request_redraw()` never runs—leaving the stale overlay in the launcher pixmap.

### M7. Async closing of a parked resident app races the newly opened app [New]

- [host.c](file://~/g80_retromod/apps/launcher/host.c#L130-L147): `host_open()` checks `host_free_mb()` **before** freeing the old app's memory, then fires async `host_close(..., 2000, 4000)` and synchronously invokes `host_spawn()` for the new app (`147`).
- Both a closing heavy resident app (up to 2–4 s before `SIGTERM`/`SIGKILL`) and the newly launched app run simultaneously, competing for RAM, media refcounts, and external devices.

### M8. Power-off broadcasts (`EVT_POWER_STATE_NORMAL_OFF` / `LOGIC_OFF`) dropped by `g80launcher` [Round-1 F5 verified]

- Verified in `UIStateManagerDaemon`: `UISHHandlePowerKeyEvent` -> `SendPowerStatusNotification` (`0x8094030..0x8094120`) broadcasts `EVT_POWER_STATE_NORMAL_OFF` (`0x321`) at `0x81734de` and `EVT_POWER_STATE_LOGIC_OFF` (`0xc8b`) at `0x8173980` to `APP_ALL` (`0x400`) and transitions display to `APP_STANDBY` (`22`).
- `shell_core.c:529` forwards these as `SH_EV` (`ev ...`), and `launcher.c:252-253` discards `SH_EV`—so neither `launcher` nor running apps flush/park before power-off unless `EVT_REQUEST_BG` happens to arrive too.

---

## 3. Low & Operational Integration Findings

### L1. OEM 4-crash `UISM` relaunch cutoff (`OnHandleAbnormalTermination`) [Round-1 F3.1 proven]

- Disassembly of `UIStateManagerDaemon` `OnHandleAbnormalTermination` (`0x80ad1c4..0x80ad8e3`) confirms per-app counter tracking (`0x198(%ebx)`): at **`0x80ad542`**, `cmpl $0x4, 0x4(%eax)` / `jle 0x80ad58d` caps relaunches at **4 abnormal terminations** (`<= 4`), branching past relaunch to `0x80af1ec` on the 5th crash.

### L2. `"Off"` bitmap omits `"Press BACK"` and tells user to `"Remove the card"` [New]

- [mkbitmaps.c](file://~/g80_retromod/apps/shell/tools/mkbitmaps.c#L25-L26):
  - `unavailable`: `"Press BACK. Restart the car to try again."`
  - `off`: `"Apps is turned off"` / `"Remove the card and restart the car."`
- Two mismatches when triggered from Settings (`Turn Apps off`, [ui.c](file://~/g80_retromod/apps/launcher/ui.c#L580)):
  1. It omits `"Press BACK"` even though [shell_core.c](file://~/g80_retromod/apps/shell/shell_core.c#L469) handles `BACK` to exit the screen.
  2. Turning off from Settings writes the persistent `disabled` flag (and sets `c->off = 1` in `apps/shell`), so removing the card does **not** re-enable Apps or switch back to `AppXMData` on reboot (unlike `g80cp_off` kill-switch mode, which bypasses the screen via `execv`).

### L3. Minor launcher/X11/installer edge cases [New]

- **Redundant `FG` redraws ([win_x11.c](file://~/g80_retromod/apps/launcher/win_x11.c#L105-L123), [launcher.c](file://~/g80_retromod/apps/launcher/launcher.c#L233-L239)):** `SH_FG` triggers `draw_frame()`, sends `"drawn"` immediately after async `XFlush()`, and then receives `MapNotify` (`123`) and `Expose` (`105`), which call `request_redraw()` a second time.
- **`host_free_mb()` includes `tmpfs`/`QSharedMemory` ([host.c](file://~/g80_retromod/apps/launcher/host.c#L56-L84)):** On Linux 2.6.37 (`MemFree + Buffers + Cached`), `/dev/shm` (`16M` in `/etc/fstab`), `/tmp` (`20M`), `/var/run` (`4M`), `/var/lock` (`4M`), and `/run` (`tmpfs` in `/etc/rc.d/rc.sysinit`) count toward `Cached` as if reclaimable.
- **`AppEngineAppUsage` not updated by `apps/shell`:** OEM `AppEngineQML.cpp:595-619` updates `"AppEngineAppUsage"` `QSharedMemory`; `apps/shell` does not. When switching from `app25` to another OEM app, `AppEngineBase::IgnoreKeyWhenTouched` (`DHAVN_AppFramework_AppEngineBase.cpp:1815-1838`) compares `GetRearGuiApp()`/`GetFrontGuiApp()` against stale IDs rather than `APP_XM_DATA` (`25`).
- **Parked resident apps skip ping watchdog ([host.c](file://~/g80_retromod/apps/launcher/host.c#L632)):** `host_park()` sets `a->bg_sent = 1`, which disables watchdog pings until unparked.
- **Pin/Unpin `app_menu` has no touch entry ([ui.c](file://~/g80_retromod/apps/launcher/ui.c#L683-L692)):** Opened only via `G80_KEY_MENU`.
- **Interpreted apps bypass `g80_pids` ([AppUpgrade](file://~/g80_retromod/apps/install/AppUpgrade#L733)):** `proc_exe` matches binary paths on card/`/usr_data/g80`, not `python`/`sh` scripts detached from `g80launcher`.
- **Unpatched secondary Home icon variants:** `DHAVN_AppHomeScreen_InitData.cpp:273,284,300` uses `IMG_ICON_MAIN_XM_DATA_180` (`ico_home_180_sxmdata_*`), while `MENU_MODEL_MAIN` (line `241`) references `IMG_ICON_XM_DATA` (`/app/share/images/AppHome/ico_home_sxm_data`, line `142`), and `ico_home_226_sxmdata_*.png` also exists on disk unpatched.

---

## 4. Verified-Safe / OEM Constraints (Confirmed OK)

- **USB mount prefix & `X_OK` under OEM `udisks`:** `/media` is a symlink `./rw_data/media`, matching [media.c](file://~/g80_retromod/apps/launcher/media.c#L175-L178) (`/rw_data/media/`). Note that `/lib/udev/rules.d/91-usb-storage.rules` restricts automounting to direct front/rear sockets (`!hub` DEVPATHs) and partition 1 only (`ID_DH_MOUNT_FRONT=="empty"`).
- **`BlendOverlayFb` disabled in OEM framework:** Confirmed `#if 1 return; #endif` in `DHAVN_AppFramework_AppEngineBase.cpp`, so no Qt overlay framebuffer blits over X11 `app25`.
- **`DHAVN_WM` stacking behavior:** `DHAVN_WM/src/dhavnwm.cpp:75-88` only calls `XRaiseWindow` on `m_frontOSD`/`m_rearOSD`, never fighting `apps/shell`'s `XRaiseWindow`. `checkAgreeApp()` (lines `53-58, 98-107, 125-128`) flips `m_agreed` once on any `1280x720` non-agree app after user clears Agree (`AppStandBy` -> `AppMainMenu`), before `app25` is opened.
- **`DHAVN_Upgrade/src/main.cpp:174` & `/app/lib` linking:** `/etc/ld.so.conf` explicitly includes `/app/lib`, so `live_swap` restoring OEM `AppXMData` does not fail library resolution for `/app/lib/*.so` despite dropping env vars.
- **`apps/sdk/g80_draw.c` (`201-353`):** Word-wrapping, UTF-8 ellipsis backup, button alpha grouping, and toast painting have clean memory and bounds handling.

---

## 5. Triage decisions (2026-12-02)

**Nothing here bricks the car.** Checked in code: every `/app` write is `<target>.g80new` → verify → rename
(backups too), so an interruption or power cut leaves at most a mix of old and new files, never a truncated
binary. The shell's USB kill switch (`g80cp_off` → `execv` of the factory AppXMData) and the re-runnable
restore cartridge stay available, and only app 25's files and `/navi` are touched.

| Item | Class | Decision / state |
|---|---|---|
| M4 reverse camera during/after a guide run | **safety: must be proven before the car** | **CLOSED on the car 2026-12-03** (Excursion 17, two runs, `excursion17/x17_20261203_163520` and `_193140`): the camera came up in R both **during** our update app (Q2) and **after** UISM logged `OnUpgradeAppFinished` (Q1), every time, 0.2-0.5 s after the MICOM `83 90 00 02 04 01` frame. The leftover `FrontDisplayStateEngine+0x64 = 1` does not block it. Owner: picture shown in all four shifts. Side effect: our guide band stays stacked above AppCamera and its text shows over the camera picture (see the next row). Emulator gear event: still open (Q3 ground truth is now in `events_*.txt` / `bus_*.txt`). |
| ↳ band over the camera | cosmetic, **not urgent** (owner 2026-12-03: the install is short and the text does not get in the way even while backing up) | Car 2026-12-03: over the camera the band's **background is invisible and only its text shows**; where the bottom band overlapped AppCamera's bottom-right top-view button, that button turned partly see-through (top band in part 2: no effect). Explanation `[I]` in docs/33 section 8. If ever done: `guide.py` / x15_osd unmap their band while R is engaged (`CarIF M[4]S[1]`, `EVT 3204`) and map it again on `3205`. |
| ↳ M4 on the car | measurement | Excursion 17 card (`tools/excursion17/`, pointer in `human_excursion.md`): runs as UISM's update app exactly like the Apps installer's guide (same bottom band, exit 0, no `EVT_RESPONSE_UPGRADE_CANCEL`), asks for R then P **during** the run (Q2) and again **after** UISM logged the update app's end (Q1, part 2 outlives the update app), and records what the unit does on R (Q3: MICOM `8390 04 xx` frame, UISM `CarIF M[4]`, `EventFlow ID[3204/3205]`, AppCamera log, D-Bus `EventCarIFStatus` / `BroadcastEvent`, AppCamera window map state and stacking). Changes nothing on the unit. Emulator: unattended and injected-gear runs (`tools/excursion17/emulator_e2e.sh`, SHIMS M9); camera picture itself car-only. |
| H3.2 disarmed SD hides an armed USB stick | recovery path | FIXED: the first `armed` card wins; the guide hands its pick on (`G80CP_SRC_MP`). test_installer T22. |
| H3.1 USB label with spaces | recovery path | FIXED: mounts read line by line with `\040` unescaped; `mount_opts` too; guide.py quotes every remount (`shq`). T22. |
| M1 selftest passes without libX11 | install gate | FIXED: selftest fails unless libX11 loads and all 23 X symbols resolve (all exported by the factory `libX11.so.6`, checked). Shell 1.0.2. |
| H4 rebuild without `--arm` deletes `g80cp_off` | kill switch | FIXED: only `--arm install|restore` removes it. |
| H5 grandchildren keep the medium busy | nav SD left rw | FIXED: `host_reap` SIGKILLs the process group. Launcher test `media_orphan` (fails without the fix). |
| M8 power off not seen | nav SD left rw | FIXED, and the review was wrong about one point: power-off events are broadcasts, and the shell **did not forward broadcasts at all**. Now 801/3211 go through as `ev` lines and the launcher closes the app. Shell test, launcher test `power_off`. Launcher 1.3.2. |
| H2 stale `/navi` after a pull with an app open | nav until restart | FIXED in the launcher 1.9.3 (2026-12-22; emulator, not on the car yet): it runs `sudo -n /bin/umount -n -l <device>` after killing the card's apps. The earlier note that meego may not run `/bin/umount` was wrong: the factory `/etc/sudoers` lists it. The restart toast remains only for when that fails 3 times (spec 70 §3) |
| H1 popups dropped in Apps | UX | FIXED 2026-12-22: shell 1.2.0 passes them on, launcher 1.9.2 draws and answers them (specs 10 §3.1 and 30 §5.3). E2E E11. |
| M2 restore without rollback | cosmetic | ACCEPTED: a mix only affects labels/icons, restore can be re-run, backups are kept. |
| M3 XAUTHORITY fallback, M7 close/open overlap | minor | LATER. |
| M5, M6, H6, L1-L3 | nits | LATER / documentation only. |
