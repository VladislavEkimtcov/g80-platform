# 35 — Apps core review: what was checked, fixed, refuted, still open (2026-12-02)

An external review of `apps/install`, `apps/shell` and `apps/launcher` against the OEM firmware listed 12
findings (F1–F12). Each was checked against the code, the firmware and car/emulator evidence. The review
itself was deleted; this note is what an agent needs from it. Fixes: commit `113a159`.

## Fixed (commit 113a159)

| Item | What was wrong | Fix / proof |
|---|---|---|
| F1 | Shell looked for `g80cp_off` only at `/media/<x>/`; the car mounts sticks at `/media/front_usb/<label>/` (docs/06, car 2026-11-16) | `marker_below()` depth 2, no symlinks. Shell 1.0.1. Guest test: depth 1+2 found, depth 3/symlink ignored |
| F7 | Hosted apps are in their own process group (`host.c` `setpgid`), so the shell's `kill(-launcher_pgid)` missed them; a SIGSTOPped bg app never saw EOF and kept its medium rw | `PR_SET_PDEATHSIG(SIGKILL)` in the app child. Launcher 1.3.1. Proven on the 2.6.37 guest kernel with a stopped child |
| F3.2/3 | Unsupported software version → empty `fact_sha` → installer ran the car's own `AppXMData --version`; on timeout only `su` was killed (child orphaned). `guide.py` had the same hole whenever the sha was not a known factory one | Both run `--version` only on a file containing `hello g80shell/1`; timeout also does `pkill -9 -f '<exe> --version'`. Test in `test_installer.sh` T15 fails on the old installer |
| F3.4 (part) | `root_ro` before the live swap fails (old app 25 holds the unlinked binary; 2.6.x refuses ro with open unlinked files) and was never retried | `ROOT_WAS_RO` kept on failure; `finish()` retries after the swap |

## Refuted (do not "fix")

* **F3.4 "live_swap never kills card apps"** — wrong: `live_swap` TERMs then KILLs every `g80_pids` process at
  its end (`AppUpgrade`, after the relaunch wait).
* **F4.3 "guide.txt lost on reset"** — `restart_unit()` writes `restart.txt` (results + every guide line) and
  syncs before the reset. Only the one `guide action=… outcome=…` header line is missing.
* **F4.4 "hardcoded -SD on USB"** — `AppUpgrade` ignores its argv; it finds the card by its manifest.
* **F2.5 "SIGKILL of the ro helper corrupts sync()"** — `sync()` is uninterruptible; SIGKILL lands after it.
  "Starts the app anyway on ro media" is deliberate (logged; the app runs without saves).
* **F6 rear seat controller key bleed** — not applicable to this car: micom `rear_monitor 0`,
  `variant_rear_usb 0` (docs/13, micom parameters row of the car run). The RRC→front key mapping in `shell_key_name()` is harmless here.
* **F9.1 "header under DHAVN_WM's 93 px bar"** — E2E screenshots under real UISM (`scratch/apps_e2e/*/E4_durak.png`)
  show the launcher header (BACK, title, clock) on top. A transient OSD banner (volume etc.) can still cover
  it briefly; hard BACK works regardless.
* **F10 `.lge.upgrade_enc.xml`** — the Update gate reads `.lge.upgrade.xml` + `.ver` (proven on the car and in
  E3 through UISM). Leaving `_enc.xml` untouched is fine.
* **E2E blind spot "Bin/Lib stripped"** — deliberate: AppNavi without maps crash-loops at boot (header of
  `apps/tools/emulator_e2e.sh`).

## Unproven — needs ground truth before any change (safety mandate: measure, don't guess)

* **F4.1/F4.2 send `EVT_RESPONSE_UPGRADE_CANCEL` (3019) and `LgeDBus_MainImageUpgrade` before the reset** — many car
  runs (probes, x15 cards, launcher card) exited without either and the unit worked normally afterwards;
  `OnUpgradeAppFinished` only logs (docs/13). `MainImageUpgrade(0)` is the OEM updater's "upgrade end" to the
  MICOM; sending it outside an OEM upgrade is untested. Only revisit if a car run shows UISM stuck after
  Cancel/refusal (e.g. AppNavi not restarting, Update button state wrong).
* **F3.1 UISM 4-crash cap per app per boot** (review cites `0x80ad542`, not re-checked). Already mitigated:
  `live_swap` starts app 25 itself when UISM does not relaunch within 15 s.
* **F9.2 `T_BACK_MS` = 150 ms** (spec 30/20) — an app whose frame takes >150 ms is closed on BACK. No timeout
  seen in any E2E log (`grep "no answer to BACK" scratch/apps_e2e`). Watch for it on the car (launcher log),
  then consider 400–500 ms (spec + SDK docs + launcher patch bump).
* **F8 `T_STOP_MS` = 100 ms SIGSTOP after bg** — writes are atomic (`g80_write_atomic`), so no corruption; the
  real effect is a stopped app keeps its medium rw until it resumes/closes (same with any delay).

## Open — real gaps, not done

* **F5 power-off broadcasts: DONE since** (801 and 3211 reach the launcher, which closes the open app: docs/37 M8,
  spec 10). As written on 2026-12-02: `shell_on_event` drops every `APP_ALL` broadcast except `EVT_LANGUAGE_CHANGED`.
  If UISM broadcasts `EVT_POWER_STATE_LOGIC_OFF` 3211 / `NORMAL_OFF` 801 / `REQUEST_SAVE_UNSAVED_DATA` 3100,
  forwarding them to the launcher (close apps, return media to ro) would avoid a dirty FAT on ignition off
  while an app runs. First capture what UISM actually sends at ACC off (shell log `log_broadcast` lines on
  the car, or MICOM ACC-off in `micom_sim`); this is a shell→launcher protocol change (minor/major bump).
* **F2.4 busy SD pull leaves a stale `/navi` mount** (E2E E4 notes it). Re-insert works in the emulator; real
  hardware re-insert after a busy pull is untested (possible `mmcblk1p1` naming).
* **F2.1 `/navi` names are not UTF-8** (`iocharset` euc-kr from `/etc/fstab`, cp949 when the unit's media service mounts it) — app ids and data file names should
  stay ASCII. `í` is the byte `ED` in readdir, and a UTF-8 name from a JSON list does not open (seen on a card, 2026-12-28). An app that takes
  file names from people uses `g80_find_file` (SDK, spec 20).
* **F11/F12 polish** (not bugs on this car): launcher clock without `tzset()` (stale after a time-zone/DST
  change in Settings) and 12 h only; English-only launcher chrome; `SH_FG` rescans and re-decodes every icon
  synchronously (fine at ~3 apps; tile→FG measured 1.5 s in E2E `perf.txt`); pin state stored in the card's
  `app.json`.

## Not run after the fixes

* `apps/tools/emulator_e2e.sh` (full) — instance 1 was busy. Run it before the next car card.
* Cartridge not rebuilt: `apps/tools/make_cartridge.sh <card> --arm install` so the manifest carries shell
  1.0.1 / launcher 1.3.1.
