# Diagnostic Access & Maintenance Tooling Guide

## 1. Zero-Gas Bench & In-Car Diagnostic Power Setup

To safely inspect, test, and repair the vehicle's infotainment system without idling the engine:

* **In-Car Maintenance Setup:** Connect an automotive battery tender / maintainer (12V, 15A–25A) to the 12V AGM battery or under-hood jump terminals. Place the vehicle in **Ignition ON / Accessory Mode** (press the Start button once without your foot on the brake pedal). The head unit operates indefinitely with zero fuel consumption and zero battery drain.
* **Bench Diagnostic Setup:** The head unit can be removed in ~10 minutes (unclip the front trim bezel and remove 4 retaining screws). Power the unit with a standard 12V 5A DC bench power supply connected to pins B+, ACC, and GND on the main rear harness connector.

---

## 2. The 3-Second Maintenance Channel (USB / SD)

### Execution Architecture:
* When an update medium is detected and the user navigates to **Settings $\rightarrow$ System Info $\rightarrow$ Update**, the head unit executes `/tmp/AppUpgrade` with root privileges.
* ⚠️ **What enables the Update button (corrected 2026-11-15, evening).** An earlier version of this section said the button only reacts to USB media. That was wrong; it came from an emulator whose SD slot and USB controller sat at the wrong PCI addresses (see "Why the first conclusion was wrong" below). Verified in the emulator with the unpatched factory UI:
  - The button is bound to `EngineListener.usbUpdatePresent`. AppSettings sets it when it receives `EVT_USB_MOUNTED` (event 5) whose content mask has an update bit (`DHAVN_AppSettings_AppEngine.cpp` lines 581–596 in the OEM debug sources) and clears it on `EVT_USB_REMOVED`.
  - UISM sends that same event for **both media**: for a USB stick after its content search (`OnHandleUsbMountedAfterSearch`), and for an SD card in `/navi`, at boot and on hot insert, when the card carries `AppUpgrade` and `.lge.upgrade.xml`. Despite its name the event is not USB-only.
  - Whether the update bit is set depends on `CheckUpgradeVersion` (UISM `0x8085c5a`), which compares the medium's `.lge.upgrade.xml` with the installed software: first the numeric fields of `<version>`, then `<build-date>`. UISM logs `Upgrade Version Compare Result:[n] … HU:[installed] XML[medium]`.

    | Result | Meaning | Update button |
    |---|---|---|
    | 1 | medium older than the head unit | disabled (grey) |
    | 2 | same version and build date | enabled |
    | 3 | medium newer | enabled |

  - Emulator runs (overlay `t1`, factory `DHAVN_AppSettings_System_SystemInfo.qml`, factory `fstab`, installed software `DH.USA.SOP.10.031` / 2023-07-12):

    | Medium | Manifest version | Result | Button | Launched |
    |---|---|---|---|---|
    | SD card, present at boot | 10.031 (same) | 2 | enabled | `/tmp/AppUpgrade -SD`, exit 0, report on the card |
    | SD card, inserted while running | 10.031 | 2 | enabled (after the "Navigation is currently unavailable" popup) | not run |
    | SD card, inserted while running | 10.030 / 2022-07-12 | 1 | **grey** | n/a |
    | USB stick, console port, no SD card | 10.031 | 2 | enabled | `/tmp/AppUpgrade -USB`, exit 0 |
    | USB stick, console port, no SD card | 10.030 / 2022-07-12 | 1 | **grey** | n/a |
    | USB stick, console port, no SD card | 10.032 (downloaded + 1) | 3 | enabled | `/tmp/AppUpgrade -USB`, exit 0, report on the stick |
    | no medium | n/a | n/a | grey | n/a |

  - **The comparison, field by field (disassembled 2026-12-23 from the shipped UISM; not re-run in the emulator).** For `DH.USA.SOP.10.031` UISM compares, in this order: the country (`USA`; a mismatch gives result 0, grey button), the release step (`SOP`), the **last number** (`031`, decimal), then the build date (last line of `/etc/version.txt`). The fourth field (`10`) is parsed and thrown away, so raising it changes nothing. Installed higher = 1, equal = 2, medium higher = 3. Only 3 raises the "update found" pop-up on insert, or 2 when `/etc/upgrade_fail` exists (a failed update).
  - **The gate is the only version check before the updater runs.** The launch itself (`OnHandleUpgrade`, UISM `0x80d48fc`, event `EVT_REQUEST_UPGRADE`) does not compare again. The factory Settings pages send that event only while `usbUpdatePresent` is set; no page of the engineering menu sends it (its S/W Update page only lists versions, although the `AppEngineering` binary has a `LaunchUpgradeViaUSB` method).
  - **Keeping an unwanted factory update out (idea, not built, not tried on a car).** Raising the unit's own `USA` line in `/etc/version.txt` (for example `10.031` to `10.900`) should make every factory card or stick "older": no pop-up, grey button. Raising only the build date stops a reinstall of the same release but not a newer one. Costs: SW Info, the diagnosis data on MOST and the version sent to MICOM would show the changed number; our own cards (stamped `10.032`) would be grey too until stamped above it; and the Apps installer refuses a unit whose version or build date is not in `known_versions.txt`. It does not stop work done with a diagnostic tool on other modules.
  - **Blocking the factory update on one card (g80-installer 0.9.0, `g80installer/factory.py`).** The other way round: the card's own manifest gets `<version>` `10.000` and `<build-date>` `2000-01-01`, so UISM finds it older (result 1): grey button, no pop-up. The original stays on the card as `.g80_factory_upgrade.xml`. On an armed card the stashed manifest is changed (and its hash in STATE), so the block holds after the disarm. The `.ver` CRC of the manifest is left as it was; only the factory updater reads it. The rule is the emulator row `10.030` / 2022-07-12 above; the exact values `10.000` / 2000-01-01 have not been run in the emulator or a car yet.
  - **Consequence for our cards.** A card built from the downloaded package with an unchanged manifest is only "the same" as a car that already runs that package and "older" than a car running anything later. The builders (`tools/carprobe/make_sd.sh`, `androidauto/probe/make_sd.sh`, `carplay/install/make_sd.sh`, `carplay/stage2/make_sd.sh`) therefore raise `<version>` and `<versionCountry>` by one with `tools/bump_upgrade_version.py` (`DH.USA.SOP.10.031` → `10.032`) and re-sign the manifest's `.ver` line. UISM reads only `<version>` and `<build-date>` from the file; nothing checks `<essentials>` or `<upgrade-key>` before our `AppUpgrade` runs.
  - **Confirmed on the car 2026-11-16.** Installed `DH.USA.SOP.10.031` (screen: `DH17MY.USA.SOP.04.031`), cards stamped `10.032`: Update was active with the SD card and with the USB stick alone, and both ran `AppUpgrade`. The SD card must go in after the head unit has finished booting (about two minutes); earlier it is not detected and MAP shows "Map data was not detected". The car's console port is `usb1/1-1` on EHCI `02:02.1` (the second `front_usb` rule in `91-usb-storage.rules`), not `2-2`. Details: [docs/13 §12](13_carplay_investigation_log.md).
  - **Why the first car run failed (written before the 2026-11-16 run; cause (a), the unstamped manifest, fits what was then seen).** SD versus USB does not explain it. Candidates, none confirmed: (a) the car's installed software compares as newer than 10.031 / 2023-07-12 (now covered by the version + 1 stamp, unless the car is more than one step ahead); (b) the card was never mounted: `fstab` mounts the slot as `vfat` only (an exFAT card is not mounted; see "Card size" below), and `fstab` and the udev rule expect a FAT32 file system on partition 1 of an MBR card (`/dev/mmcblk0p1`); (c) a region mismatch in `CheckUpgradeVersion` (it compares the country part for some variants; not decoded). To tell them apart on the car: Settings → General → SW Info shows the installed version, and a mounted but rejected navigation card raises the "Navigation is currently unavailable. Please check the SD Card." popup, while an unreadable card raises nothing.
  - **Why the first conclusion was wrong.** The factory udev rules and UISM itself match the car's exact sysfs paths: SD host at `pci0000:00/0000:00:17.0/0000:01:00.0/0000:02:04.0` (`91-sd-partition.rules`, and UISM's `FindMMCDevice` reads `…/0000:02:04.0/mmc_host`), console USB host at `…/0000:02:02.1/usb1/1-1` (front) and rear USB host at `…/0000:02:08.3/usb2/2-1` (rear) (`91-usb-storage.rules`). `g80emu` matches this exact physical dual-EHCI layout discovered during Human Excursion 1 (SHIMS H9), and the QML patch that had been added to make the button work (SHIMS R8) is gone.
* **Layout of the genuine update/navigation SD card (read from the raw device, 2026-11-15).** 32 GB card (62,552,064 sectors).
  - MBR: empty boot code, disk signature 0, one partition: type `0x0B`, not active, CHS fields `fe ff ff`, start sector 8192 (4 MiB), 62,543,872 sectors (to the end of the card).
  - FAT32 boot sector: OEM name `BSD  4.4`, 512 bytes/sector, 32 sectors/cluster (16 KB), 32 reserved sectors, 2 FATs of 15,263 sectors, media `f8`, 32 sectors/track, 255 heads, hidden 8192, FSInfo at 1, backup boot sector at 6, label `NO NAME`.
  - `BSD  4.4` is what macOS `newfs_msdos` writes, so this card was last formatted on a Mac, not at the factory, and the head unit accepts that layout.
  - The first test card (4 GB) differed: partition at sector 63, marked active, OEM `MSDOS5.0`, 4 KB clusters, 1322 reserved sectors, label `SD`. It was rebuilt to the layout above (same MBR entry, `newfs_msdos -F 32 -c 32 -v "NO NAME"`, which gives the same OEM name, cluster size, reserved sectors and FAT count) and loaded with probe v6. Whether the old layout had anything to do with the grey Update button is not known; Linux mounts both.
  - A full image of the rebuilt card (`dd` of the 4 GB card), inserted into the emulated SD slot while the head unit was running: mounted at `/navi`, `Upgrade Version Compare Result:[3]` (`10.032` against installed `10.031`), stock Update button enabled, Update → OK ran `/tmp/AppUpgrade -SD` (probe v6) to exit 0 with the report in `/navi/g80probe/`.
* **Card size: no 32 GB limit found in the software (2026-12-29; not yet tried on a car).**
  - Kernel 7.65 decodes the SDHC/SDXC capacity field in full (22 bits x 512 KB, up to 2 TB; `mmc_sd_setup_card`, `0xc12185d8`), `CONFIG_LBDAF=y`. It has no "SDXC" name: a bigger card is logged as `SDHC`. No size check was found in the mount rules, and `UIStateManagerDaemon` imports no `statfs`, `statvfs` or `ioctl`. `AppNavi` does use `statfs` (what for: not looked at).
  - Emulator, factory kernel and mount rule: FAT32 cards of 64, 128 and 256 GB mount at `/navi`; a file written near the end of each reads back identical. A 128 GB card with the apps stored past the 32 GB mark: 1,112 of 1,112 files identical, UI normal. The emulated controller is not the car's (`10db:801e`), so the electrical side is open.
  - **Format: MBR, one FAT32 partition (type `0x0C`).** Cards above 32 GB come as exFAT. The unit does have an exFAT driver (Tuxera `texfat.ko`, kernels 7.48 and later; loads and mounts by hand), but `/etc/fstab` says `vfat` for the slot, so an exFAT card is not mounted there. exFAT on USB: `AppMediaPlayer` knows the name `TEXFAT`; the automounter is untested. No GPT (`CONFIG_EFI_PARTITION` is off).
  - Clusters of 32 KB (64 GB) or 64 KB (128 GB) keep the FAT as small as on the factory 32 GB card (about 8 MB), so counting free space takes no longer.
  - The owner's manual warns against cards other than the supplied one ("damage ... due to heat related deformation") and names no maximum size.
* **Where a USB stick is mounted.** The factory automounter (`DHAVN-automounter` via udisks) mounts partition 1 at `/media/front_usb/<volume label>` (console port) or `/media/rear_usb/<…>`; a stick labelled `NO NAME` was mounted under its volume ID (`24CA-2B68`) instead. `/media` is a symlink to `/rw_data/media`, so `/proc/mounts` lists `/rw_data/media/front_usb/…`. The udev rule only accepts a stick plugged directly into the port (not through a hub) that is not USB 1.x and not write-protected, and only while nothing else is mounted on that port. The mount is read-write, owned by `meego`.
* ⚠️ **Exact launch sequence:** Re-derived from `UIStateManagerDaemon` and `/etc/sudoers`: the head unit runs `sudo /bin/cp -f <medium>/AppUpgrade /tmp/AppUpgrade`, then `sudo -E -n /tmp/AppUpgrade -SD|-USB`. UISM parses `.lge.upgrade.xml` (version, build date) but does not itself read the `.ver` CRC list. Details: [doc 13 §6.1](13_carplay_investigation_log.md).
* `AppUpgrade` is **not locked down with cryptographic signatures**. It is validated solely by a standard signed CRC32 checksum recorded in the plaintext manifest file `2017_G80_9_2_in_touch_USA.ver`.

### Built-in Manufacturer SSH Provisioning:
Static analysis of `AppUpgrade` confirms that LG Electronics automotive developers specifically built native SSH diagnostic provisioning routines directly into the update tool (`0x8057650`):
1. Automatically creates `/home/meego/.ssh` with permissions `0700` (`chmod 0700`).
2. Assigns directory ownership to UID/GID `500:500` (`chown meego:meego`).
3. Writes a default diagnostic public key (`:ssh/authorized_keys`).

### Rapid Maintenance Deployment Workflow:
Rather than undergoing a lengthy 90-minute full-system reflash, targeted diagnostic scripts and configuration repairs can be executed in under **3 seconds**:
1. Prepare a lightweight maintenance payload (`AppUpgrade`) that:
   * Installs the owner's diagnostic SSH key into `/home/meego/.ssh/authorized_keys`.
   * Applies the DTS audio ALSA/PulseAudio configuration patch.
   * Ensures the OpenSSH server daemon is listening on port 22.
2. Run `tools/update_checksum.py` to calculate the CRC32 checksum and update `2017_G80_9_2_in_touch_USA.ver`:
   ```bash
   python3 tools/update_checksum.py 2017_G80_9_2_in_touch_USA.ver AppUpgrade custom_AppUpgrade
   ```
3. Copy the three bootstrap files to the root of a FAT32 USB flash drive or SD card (MBR, one partition). The manifest version must not be older than the installed software; the card builders raise it by one (see above):
   * `.lge.upgrade.xml`
   * `2017_G80_9_2_in_touch_USA.ver`
   * Your maintenance script / binary (`AppUpgrade`)
4. Insert the USB drive into the console USB port (directly, no hub) or the SD card into the dashboard slot, then Settings → General → SW Info/Update → **Update** → OK.
5. The maintenance script executes cleanly in **under 3 seconds**.

---

## 3. Console USB Port Hardware Behavior

### Hardware Rules:
* The console port acts as a **USB Host**. (Correction: the 7.65 kernel *does* set `CONFIG_USB_GADGET=y` with the Intel EG20T device controller, probably for CarPlay/iAP2 role switching. Treat the console port as host-only until that's verified.)
* Do not attempt to connect a computer directly via a USB-A to USB-A cable (host-to-host collisions).

### Supported Peripheral Adapters (default 7.65 kernel), corrected 2026-11-11:
* **CDC-Ethernet Adapters:** ❌ **Not supported** in 7.65 (`# CONFIG_USB_NET_CDCETHER is not set`, no `cdc_ether.ko`). Only kernels 7.40–7.63 had it.
* **Android USB Tethering (RNDIS):** ❌ **Not supported** in 7.65 (`# CONFIG_USB_NET_RNDIS_HOST is not set`, no `rndis_host.ko`).
* **CDC-NCM devices:** ⚠️ Possibly. MCCI's `mccicdcncm_net.ko` ships and matches the NCM class (`ic02isc0D`). Untested.
* **SMSC LAN95xx and MosChip MCS7830 USB-Ethernet adapters:** ✅ Modules ship (`smsc95xx.ko`, `mcs7830.ko`). This is the most promising no-rebuild option for a diagnostic link.
* **ASIX AX8817x Adapters:** **Not supported** (`CONFIG_USB_NET_AX8817X is not set`).
* **No DHCP client** ships in the rootfs. Assign a static IP from the maintenance payload.

---

## 4. Establishing a Diagnostic Shell

Once connected via a supported USB Ethernet adapter (see above):
```bash
ssh -i ~/.ssh/id_rsa meego@<headunit-ip>
```
⚠️ **Factory `sshd_config` restrictions (verified 2026-11-11):**
* `AllowUsers meego@172.16.0.101`: only user `meego` is accepted, and **only from client IP `172.16.0.101`**. Set your laptop to that address, or have the maintenance payload relax this line.
* `PermitRootLogin no`: `ssh root@…` is refused. Use `meego`, then `sudo` (check `/etc/sudoers`).
* The factory K2L tooling assigns the head unit `172.16.0.100` (`/app/bin/K2L-init`, see doc 09). A `172.16.0.0/24` link with the laptop at `.101` therefore matches LG's own engineering setup.
Technicians can then directly verify ALSA routing, inspect D-Bus message streams, and validate peripheral connectivity.

---

## 5. Offline Binary & Filesystem Inspection (Unpacked Tree)

To develop maintenance payloads or audit existing system daemons without being connected to the physical vehicle, technicians can inspect the fully unpacked firmware filesystem at:

**[`~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/)**

* **Rootfs Inspection:** [`rootfs/`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs) allows direct inspection of system daemons, D-Bus service configs ([`/etc/dbus-1/system.d/`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs/etc/dbus-1/system.d)), ALSA sound configs ([`/etc/asound.conf`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs/etc/asound.conf)), and initialization scripts ([`/etc/init.d/`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs/etc/init.d)).
* **Updater Binary Analysis:** [`navi_apps/AppUpgrade`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/navi_apps/AppUpgrade) and update flash scripts in [`update/sbin/`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/update/sbin) can be reverse-engineered with standard disassemblers (IDA, Ghidra, radare2) to verify update execution paths.
* **Kernel & Modules:** Official kernel configs and kernel modules are available under [`boot/config-2.6.37.6.10.8.DHAVN.7.65-1.1`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/boot/config-2.6.37.6.10.8.DHAVN.7.65-1.1) and [`rootfs/lib/modules/`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs/lib/modules).
