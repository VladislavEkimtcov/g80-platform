# Firmware Emulation Guide: Testing Modifications in QEMU

> How to boot the genuine 2017 Genesis G80 (DH) 9.2" DIS firmware in QEMU on a Mac and test repair modifications against it before they go anywhere near the car.

[![Platform](https://img.shields.io/badge/Architecture-x86%20(IA--32)-blue.svg)]()
[![Emulator](https://img.shields.io/badge/Emulator-QEMU%20i386-purple.svg)]()
[![Status](https://img.shields.io/badge/Status-Verified%20boot%20to%20runlevel%205%20%2B%20X11-brightgreen.svg)]()

---

## 1. What works today (verified 2026-11-11, QEMU 9.0.2, Apple M1 Pro)

| Area | Status | Notes |
| :--- | :--- | :--- |
| Factory kernel `2.6.37.6.10.8.DHAVN.7.65-1.1` | ✅ Boots | Kernel + `append` line are read from the disk's own `/boot/extlinux/extlinux.conf`, so `/boot` modifications are exercised. |
| Disk layout `sda1`–`sda13` | ✅ All mount | Exact factory primary layout (from `boot/extlinux/mbr.bak`) + logical sizes from `/usr/sbin/installer-shell`. |
| Init (`rc.sysinit`, runlevel 5, `rc5.d/*`) | ✅ Runs | `udev`, `dbus`, `sshd`, `syslogd`, `udisks`, `DHAVN_UcsDaemon`, `DHAVN_logrotate`… |
| X11 + `dhavn_wm` + `UIStateManagerDaemon` | ✅ Running at 1280×720 | VESA driver instead of Intel EMGD (emulator shim). |
| SD card slot → `/navi` | ✅ | QEMU `sdhci-pci` + `sd-card`; mounted by the factory fstab line (`vfat,ro,codepage=949`). |
| USB mass storage (console USB port) | ⚠️ Wired, not yet tested | `usb-storage` on EHCI (`--usb`). |
| Root shell, scripted commands, file push/pull | ✅ | Over a serial console (no networking needed). |
| `gdb`, `strace` | ✅ | Ship in the factory rootfs. |
| Home screen visible | ✅ since doc 11 | Needs the MICOM simulator ([doc 11](11_handoff_micom_simulator.md)); `g80emu run` starts it before boot (it must catch the boot exchange: findings.md F11). |
| All apps load (Settings, Pandora, Aha, VR…) | ✅ 2026-11-15 | Needs `g80emu gl-install` once per overlay (software EGL/GLES2 stand-in, §4.4). |
| Networking / SSH | ❌ | The 7.65 kernel has **no** CDC-Ethernet/RNDIS driver and no PCI NIC driver (see §7). |
| Audio | ⚠️ Partial | Intel HDA is present; MOST150 optical ring / Lexicon amp obviously are not. |

Speed: kernel to runlevel 5 in about 5 s of guest time; X is up within about 30 s (TCG emulation, no hardware acceleration for x86 on Apple Silicon).

---

## 2. Prerequisites

```bash
brew install qemu e2fsprogs mtools
```

* **qemu**: `qemu-system-i386`, `qemu-img`
* **e2fsprogs**: `mke2fs`/`debugfs`/`e2fsck` (keg-only; the script finds it via `brew --prefix`). macOS can't mount ext4, so all image edits go through `debugfs`.
* **mtools**: builds FAT32 SD card / USB stick images.
* **partclone** (one-time firmware unpacking only, not in Homebrew): run `partclone.restore` in Linux/Docker or with a small Partclone `v0001` restorer to turn the image files into `*_raw.img` (see [§2a](#2a-getting-your-own-firmware-dump)).
* Unpacked firmware at `~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/` (override with `G80_FW_DIR`). See [§2a](#2a-getting-your-own-firmware-dump) for how to obtain and unpack it legally.
* About 6 GB free disk for `base.img` (or about 4 GB with `--no-vr`). Work files live in `~/Downloads/NaU/g80_emu/` (override with `G80_EMU_DIR`).

---

## 2a. Getting your own firmware dump

> **Installing apps does not need any of this.** An owner who just wants CarPlay and the other apps downloads the installer, which writes signed app packages to their SD card or USB stick; the car itself does the rest. They never decrypt firmware, never handle a key, and never read the OEM card. **This section is only for developers** who want to boot the firmware in the emulator (`g80emu`) or build/cross-check the platform against the real rootfs. If you are not doing that, skip it.

**This repository ships no Hyundai or LG files — no firmware, no decrypted images, and no OEM keys.** To run the emulator (or cross-check `pack-core` against the real firmware) you supply your own firmware, decrypted from an update you are entitled to run on your own vehicle. Decrypting firmware you own, to diagnose, repair, or interoperate with your own car, is what the DMCA § 1201 vehicle-repair / interoperability exemptions (37 C.F.R. § 201.40(b)) are for. Do not redistribute the decrypted images or the key; keep them to your own machine.

### 1. Get the official update (you already have the right to it)

The update is the genuine map / software update for a 2017–2020 Genesis G80 (DH) 9.2" unit, as distributed for your own car. Either:

* download it with the official Genesis/Hyundai navigation updater for your vehicle onto a navigation SD card, or
* copy the update files already present on your own navigation SD card, or read them off your own head unit.

The payload images (`rootfs.img`, `boot.img`, `vr.img`, `update.tar`, `IBOX.tar`) in that update use an OEM AES-128-ECB counter-keystream container with a trailing `0x4024`-byte `TER` footer (details in step 3). `vr.img` is the exception — it is not encrypted.

### 2. Where the packaging key comes from

The AES packaging key is **not an online secret**. Everything needed to derive it travels offline inside the official updater (`AppUpgrade`) that comes with the update you downloaded — and also lives on your vehicle at `/app/bin/AppUpgrade`. That updater embeds a `genesis.keystore` Qt resource and reconstructs the 16-byte key locally, with no network call, before unpacking an update.

**Mechanism and structure sizes (without offsets or key material).** The points below describe what the updater does and the exact shapes to expect, without publishing its offsets, stride formula, or the recovered key:

* **The key is derived at run time, not stored.** Neither the 16-byte AES key nor a plain copy of `genesis.keystore`'s parameters sits in readable form in the binary; `genesis.keystore` is input to a computation.
* **The derivation is an RSA unwrap in the public direction.** The updater runs RSA with the *public* key (`C^e mod N`, not a private-key decrypt) to recover a standard PKCS#1 v1.5 type-01 block whose trailing 16 bytes are the AES key.
* **Fields are stored non-contiguously.** Inside the keystore, the ciphertext, modulus, and exponent are *not* plain slices: each is read byte-by-byte using a data-derived start offset and stride computed from a 4-byte integer seed. Scanning the keystore for `010001` or a 512-character hex string will find nothing.
* **Sizes and representations** (landmarks to confirm you are reading the right bytes):
  * **Keystore resource** (`genesis.keystore`): **131,072 bytes (`0x20000`)**, embedded **uncompressed** in Qt's resource table (length-prefixed with a 4-byte big-endian size header) and written out verbatim to `/common_data/upgrade/decrypt/genesis.keystore` at runtime.
  * **Seed headers**: **4-byte little-endian integers** driving the non-contiguous start offset and stride of each field.
  * **Ciphertext (`C`)**: **raw binary bytes**, copied into a **512-byte (`0x200`)** buffer whose **trailing 256 bytes are zero padding**. Only the **first 256 bytes (`0x100`)** match the 2048-bit modulus width and are fed to RSA — passing all 512 bytes shifts the integer left by 2048 bits and produces garbage.
  * **RSA modulus (`N`) and public exponent (`E`)**: **ASCII hex**, **512 characters** (`N`, 2048-bit / 256 bytes) immediately followed by **6 characters** (`E`, encoding `0x10001` = 65537) — **518 bytes (`0x206`)** extracted in total.
  * **RSA output block**: **256 bytes (`0x100`)**, PKCS#1 v1.5 type-01 (`00 01 FF … FF 00` followed by the payload).
  * **AES packaging key**: **16 bytes (128-bit)**, the final 16 bytes of that 256-byte block.

**Where to start in `AppUpgrade` — follow strings, not symbols.** The shipped `AppUpgrade` binary is **stripped**. Do not expect internal helper names (for key retrieval or decryption) to appear in symbol tables or strings, and note that `.dynstr` only exports roughly a dozen utility `mbedtls_*` symbols (hashes, `ctr_drbg`, entropy, timing) — **not** the RSA or PKCS#1 functions. The most reliable anchors are string cross-references:

* `:decrypt/genesis.keystore` and `/common_data/upgrade/decrypt/genesis.keystore` — follow xrefs to find both the code that writes the resource out verbatim and the wrapper that reads it into the key-recovery routine.
* `GetKey Init!!!` and `GetKey Result : %s` — log messages framing the key-retrieval wrapper.
* `  ! mbedtls_rsa_pkcs1_decrypt returned %d` — error print directly inside the RSA unwrap function; start reading there and work backwards to the extraction loops.
* `/common_data/upgrade/decrypt/DecryptToPIPE` — shows how decryption is invoked during an update.

Two leads that save dead ends:

* **Ignore the self-test strings.** `"10001"`, `"  RSA key validation: "`, and the long hex constants beside them belong to mbedTLS's built-in RSA self-test, not the keystore.
* **Watch for compiler-lowered modulo.** Because GCC compiles small-constant modulo operations into signed multiply-and-shift sequences rather than `div`/`idiv`, that is how the seed-to-offset/stride math appears in disassembly. And because the keystore resource is uncompressed, look for its UTF-16BE resource name or `0x00020000` length prefix rather than scanning only zlib streams.

This repository keeps out the key, `genesis.keystore`, offsets/formulas, and any decryptor — whatever you derive from your own copy stays local on your machine.

### 3. Decrypt, then restore to raw images

The payload images have **two** layers — container encryption and Partclone — and you have to unwrap both in order. A decrypted `rootfs.img` is still not a mountable filesystem.

1. **Decrypt the container.** `rootfs.img`, `boot.img`, `update.tar` and `IBOX.tar` are wrapped in a symmetric keystream container:
   * **Footer:** strip the trailing **`0x4024`-byte (16,420-byte)** metadata footer before decrypting. It starts with the 3-byte ASCII magic **`TER`**, a 1-byte version, and a **32-byte SHA-256** digest covering the two **`0x2000`-byte (8,192-byte)** halves that follow (you can verify that hash on the raw file to confirm the footer boundary before decrypting).
   * **Cipher mode:** **AES-128-ECB** (not standard big-endian `AES-CTR`, which yields garbage even with the right key). For each **16-byte** block index `i` starting at `0`, encrypt the 16-byte counter block `LE32(i) || 0x00 * 12` (a 4-byte little-endian unsigned block index padded with 12 zero bytes) with the 16-byte key, and XOR the resulting keystream against the payload bytes before the footer.
   * **Quick self-check:** test on a small file first (`boot.img` or `update.tar`) before running `rootfs.img`. Check each stage separately: the RSA output must begin with `00 01 FF … FF 00` followed by 16 bytes; decrypted `boot.img` and `rootfs.img` should carry Partclone's header and `BiTmAgIc` delimiter; decrypted `update.tar` and `IBOX.tar` should parse as ordinary POSIX tar archives.
   * `vr.img` is **not** encrypted — skip this step for it.

2. **Restore the Partclone image.** Decrypted `rootfs.img`, decrypted `boot.img`, and plain `vr.img` are **not** raw filesystems yet — they are [Partclone](https://github.com/Thomas-Tsai/partclone) images (`v0001`: an 8-byte `BiTmAgIc` delimiter followed by a block-allocation bitmap storing only used blocks). Run `partclone.restore` on each to reconstruct the raw partition image (`*_raw.img`; `boot` is ext3, `rootfs` is ext4). Loop-mounting or running `debugfs` on the decrypted blob directly fails because it is Partclone-wrapped. (`update.tar` and `IBOX.tar` are plain tar archives once decrypted and are not needed to boot the emulator.)
   * **Note on `boot_raw.img`:** sector 0 holds a `SYSLINUX` VBR, so `file boot_raw.img` reports `DOS/MBR boot sector` even after a clean restore. Check offset `0x438` for the ext2/3/4 magic (`53 ef`) or open it with `debugfs` to confirm it restored properly. It is an **ext3** filesystem (no extents), as the factory `/etc/fstab` says.

3. **Lay out the tree.** `g80emu build` reads the raw images from `images_raw/`. It reads only one file from an unpacked `rootfs/` tree (`rootfs/usr/share/zoneinfo/America/New_York`, with an empty-file fallback if absent). **`gl-install` and `ibox-install` need more:** their builds use `rootfs/` as the compiler's sysroot, so without `rootfs/usr/include` they stop at a missing `sys/types.h`. On macOS, extract what you need with `debugfs` (`rdump`), since ext4 will not mount. Arrange `$G80_FW_DIR` like this:

```
<G80_FW_DIR>/images_raw/boot_raw.img      # boot.img:   decrypted, then Partclone-restored
<G80_FW_DIR>/images_raw/rootfs_raw.img    # rootfs.img: decrypted, then Partclone-restored
<G80_FW_DIR>/images_raw/vr_raw.img        # vr.img:     (already plain) Partclone-restored
<G80_FW_DIR>/rootfs/…                     # rootfs_raw.img extracted; at least usr/include for gl-install / ibox-install
```

Keep the recovered key, decryptor, and decrypted images local to your machine.

---

## 3. Quick start

```bash
cd g80-platform                     # your clone of this repository
emulator/g80emu build              # ~20 s; once (rebuild only when firmware/shim changes)
emulator/g80emu new baseline       # disposable copy-on-write overlay
emulator/g80emu run baseline       # headless; add --gui for a window
emulator/g80emu wait               # until the guest root shell answers
emulator/g80emu exec 'uname -a; mount | grep sda'
emulator/g80emu shot               # PNG of the head unit screen
emulator/g80emu stop
```

All commands: `emulator/g80emu help`.

---

## 4. Architecture

```
 ┌─────────────────────────────── factory images (never modified) ───────────────────────────────┐
 │ images_raw/boot_raw.img   rootfs_raw.img   vr_raw.img                                         │
 └──────────────────────────────────────────┬────────────────────────────────────────────────────┘
                                            │ g80emu build
 ┌──────────────────────────────────────────▼────────────────────────────────────────────────────┐
 │ base.img  (sparse raw, 57 GiB virtual / ~5 GB used)                                           │
 │   sda1 /boot  sda2 /  sda3 swap  [ext] sda5 sda6 (A/B slots, empty)  sda7 /rw_data (seeded)   │
 │   sda8 /log_data  sda9 /backup  sda10 /usr_data  sda11 /vr  sda12 /gracenote  sda13 /common_data│
 │   + emulator shim on sda2 (listed in /etc/g80emu-shim)                                        │
 └──────────────────────────────────────────┬────────────────────────────────────────────────────┘
                                            │ g80emu new <name>
 ┌──────────────────────────────────────────▼────────────────────────────────────────────────────┐
 │ overlays/<name>.qcow2   ← all guest writes and your modifications land here; delete to reset   │
 └───────────────────────────────────────────────────────────────────────────────────────────────┘

 QEMU "pc" (i440FX/PIIX), CPU n270 (Atom) ×2, 1 GB RAM
   IDE ── sda        VGA @00:02.0 (EDID 1280×720)     intel-hda
   EHCI @02:02.1 ── usb1: root port 1 = console/front port 1-1 (--usb, g80emu phone plug)
   sdhci-pci @02:04.0 ── sd-card (--sd)    → /dev/mmcblk0p1 → /navi
   EHCI @02:08.3 ── usb2: root port 1 = rear port 2-1 (--usb-rear),
                    root ports 2 & 3: usb-tablet (touch + jog wheel → g80-jogd), usb-kbd (hard keys)
   (all behind bridges 00:17.0 → 01:00.0, the car's own physical addresses discovered 2026-11-16
    during Human Excursion 1: factory udev rules and UISM match these exact sysfs paths, see docs/06 §2)
   COM1 ttyS0 ── tcp:4555   root shell (g80emu exec/shell/push/pull)
   COM2 ttyS1 ── tcp:4557   /dev/ttyAM0  "front" UART (display/touch MCU?) ┐ peripheral UARTs,
   COM3 ttyS2 ── tcp:4558   /dev/ttyAM3  "rear" UART                       ├ silent for now
   COM4 ttyS3 ── tcp:4559   /dev/ttyAM4  (used near upgrade-status code)   ┘
   pci-serial ttyS4 ── tcp:4560   /dev/micom → micom_sim.py (control port 4561); see doc 11
   monitor ── tcp:4556   QMP ── tcp:4563 (g80emu web)   VNC ── 127.0.0.1:5907 (headless mode)
```

### 4.1 The emulator shim (the only changes to factory files)

> The full, current list of every OEM deviation (rootfs, data, boot, virtual hardware, simulator replies, overlay drift) is kept in [SHIMS.md](../emulator/SHIMS.md). The table below covers the original rootfs shim only.

Applied to `sda2` in `base.img` at build time and recorded in the guest at `/etc/g80emu-shim`:

| File | Change | Why |
| :--- | :--- | :--- |
| `/etc/X11/xorg.conf.d/xorg.conf` | `Driver "emgd"` → `"vesa"` | QEMU has no Intel EMGD GPU. `BusID 0:2:0` is kept; QEMU's VGA is pinned to that slot. |
| `/etc/inittab` | `+ S0:2345:respawn:/sbin/emu-console` | Root shell on ttyS0. The DHAVN kernel builds the 8250 UART as a module, so `emu-console` loads it first. |
| `/sbin/emu-console`, `/sbin/emu-shell` | new | Serial console launcher (agetty with no login). |
| `/sbin/g80-jogd`, `/sbin/g80-jogd-wait` + inittab `J0`, `Jw` | new | The jog dial and touch (QEMU has no MICOM input), and the wait that has the encoder ready before UISM looks for it (SHIMS R5, §8). |
| `/etc/udev/rules.d/99-g80emu-micom.rules` | new | `ttyS1/2/3` → `/dev/ttyAM0/3/4` (peripheral UARTs) so `UIStateManagerDaemon` gets a valid fd instead of aborting (see §6). The file name is historical; these are not the MICOM link. |

Rule: **never add repairs or workarounds for repairs to the shim.** It may only stand in for hardware that QEMU lacks. Anything else would make a test pass in the emulator and fail on the car.

### 4.2 `/rw_data` seeding

On the car, `/var`, `/home`, `/tmp`, `/root`, `/app/data`, `/app/tracker` etc. are symlinks into `/rw_data` (sda7). The factory installer (`installer-shell`, lines ~1011–1090) populates sda7 once at manufacture. That content is **not** in the update package, so `g80emu build` recreates the directory skeleton (`seed_rw_data` in `emulator/g80emu`).

Known gap: the real car's `/rw_data` has years of accumulated settings and databases. Once SSH or the serial console is working on the car, pull a `tar` of `/rw_data`, `/usr_data` and `/common_data` and seed the emulator from it. That's the single biggest fidelity improvement available.

### 4.4 Graphics: EGL/GLES2 stand-in and the app load sequence (2026-11-15)

**Problem.** UISM starts the apps in a fixed sequence and waits for each group to register before it launches the next ("Launch X" / "Register X" in `/log_data/log/log.log`). Several apps draw through a `QGLWidget` (Qt 4.8 built for EGL + GLES2). The factory `libEGL.so.1` is a 9 KB wrapper around the EMGD/PowerVR driver, which has no hardware in QEMU, so those apps segfaulted in `libQtGui` at start. Pandora and Aha never registered, and Settings, which comes after them, was never launched ("The app is still initializing").

**Sequence as observed once it completes** (overlay `t1`, North America variant): MOSTMANAGER, STANDBY, CAMERA → AVP, INFO, GPS → MAIN_MENU → VR, IBOX, RADIO, BTPHONE → FMGR, XMAUDIO → XMDATA, PANDORA, AHA_RADIO → SETTING → E-MANUAL.

**What the guest already had.** The factory rootfs ships Mesa 7.9.2: `/usr/lib/libGL.so.1.2` and `/usr/lib/dri/swrast_dri.so`. Under the vesa X driver `glxinfo` reports direct rendering, "Software Rasterizer", OpenGL 2.1, GLSL 1.20, server GLX 1.2. So desktop GL works in software; only the EGL and GLES2 entry points were missing.

**Fix (SHIMS R7, `emulator/shim/gl/`, `g80emu gl-install`).** Two small libraries replace the SONAME symlinks `libEGL.so.1` and `libGLESv2.so.2`:

* `egl.c`: EGL 1.4 on GLX 1.2. One EGL config per GLX visual, window surfaces are the app's X windows, pbuffers are hidden windows. Qt 4.8 uses 17 EGL functions from `libQtGui` and 16 from `libQtOpenGL`; all are implemented.
* `gles2.c`: every GLES 2.0 entry point forwarded to `libGL` (loaded with `dlopen`, so the two sets of `gl*` symbols don't collide). Differences handled: shader source (GLSL ES 1.00 → 1.20 by removing precision qualifiers), `glGetString` (reports ES 2.0), `glClearDepthf`/`glDepthRangef`, ES-only `glGetIntegerv` names, RGB565 renderbuffers.

Build: host `clang --target=i686-linux-gnu --sysroot=<rootfs>` compiles, the guest's `gcc` links (it cannot compile: `cc1` needs `libgmp.so.3`, which is not in the image). Run `g80emu gl-install` once per overlay, then restart the VM.

**Result.** No segfaults; CAMERA, PANDORA, AHA_RADIO, SETTING and E-MANUAL all register about 2 minutes after boot. Settings opens from the home screen. AppVR (a `QGLWidget` app, steering-wheel voice key) comes to the foreground and draws correctly, so the GL path renders, not just loads.

**Still failing, for hardware reasons, and not blocking the sequence:**

* AppCamera registers, then its process dies in a kernel oops (`__mutex_lock_common`, at 13.8 s) and stays a zombie. No camera decoder in QEMU.
* AppBtPhone registers and is relaunched repeatedly; `BtUartController` traps each time. No BT UART.

Limits of the stand-in are listed under R7 in [SHIMS.md](../emulator/SHIMS.md) (software speed, no EGL images, shader rewriting).

### 4.5 A real iPhone on the emulated console USB port (2026-11-15)

```bash
emulator/g80emu run t1 --sd <card folder> --phone   # --phone: QEMU stays in the foreground process group (no -daemonize); run also starts the MICOM sim
emulator/g80emu phone plug        # iPhone connected to this Mac appears on guest port 2-3
emulator/g80emu phone unplug
```

What was found on macOS (QEMU 9.0.2, libusb 1.0.30, not root):

* With `-daemonize`, `usb-host` aborts QEMU ("crashed on child side of fork pre-exec": IOKit/Objective-C after `fork`). `--phone` therefore starts QEMU with `nohup … &` instead.
* macOS refuses to hand the device over (`libusb_detach_kernel_driver: ACCESS`) and refuses the device reset. QEMU drops a device whose reset fails, so the guest reported "unable to enumerate USB device". `guest-reset=off` fixes enumeration.
* Control transfers and interface claims work without capture, but `SET_CONFIGURATION` does not. The DHAVN kernel selects configuration 2; it fails after 5 s ("can't set config #2, error -32"), and after that every usbfs request to the phone fails and makes QEMU detach and re-attach it.
* If the guest never tries to configure the phone (`authorized_default=0` on the USB buses, set by `phone plug`), requests from the guest work reliably: device and all five configuration descriptors, strings, and Apple vendor request `0x53`, which this phone answers `01 00 00 00` (CarPlay over USB supported).

So the default mode is **control-only**: good for the probe and for `g80usb.py`, not for anything that needs a bound interface (iPod source, iAP over HID, the Pandora tile). See SHIMS H10.

**Full mode (QEMU as root): `sudo emulator/g80emu run … --phone`, then `g80emu phone plug --full`.** Verified 2026-11-15. Root alone was not enough; three more things were needed:

1. *Capture at the right moment.* QEMU only detaches host drivers where `libusb_kernel_driver_active()` returns 1, and on macOS that returns NOT_FOUND here, so QEMU never captured the phone and the interface claim failed. Capturing before SET_CONFIGURATION does not help either: macOS drivers bind again when the configuration changes. What works is SET_CONFIGURATION first, then capture (`libusb_detach_kernel_driver`), then claim. `emulator/lib/usbcapture.c` is a small library injected into QEMU (`DYLD_INSERT_LIBRARIES`, built by `g80emu run` when it runs as root) that enforces this order. It also refuses claims on interfaces the configuration does not have: once captured, such a claim recurses without end inside libusb 1.0.30 and crashes QEMU, and QEMU probes interfaces 0..15.
2. *Launch.* The injected library must not reach `nohup` or `env` (system arm64e binaries abort on it), so QEMU is started from a subshell with `trap '' HUP`.
3. *Port location.* The factory iPod code takes the port from the 8th component of the device's sysfs path. For generic vehicle type 0 it accepts `2-2`, but for vehicle type 17 (discovered on the car during Human Excursion 1, 2026-11-16) it uses `1-1` on EHCI `02:02.1`. The emulated PCI topology mirrors the car exactly: bridges `00:17.0` → `01:00.0`, console EHCI at `02:02.1` (`usb1/1-1`), SD host at `02:04.0`, and rear EHCI at `02:08.3` (`usb2/2-1` plus HID tablet & keyboard on ports 2 & 3). Inert `edu` functions at `02:02.0` and `02:08.0` ensure the guest scans functions 1 and 3.

Result: `usb 1-1`, configuration 2, `hidraw0` bound, and the head unit's own iPod stack talks to the phone (docs/13 §12). Limits: no Apple authentication coprocessor, so factory authentication fails; after the head unit resets the front port the phone stays disconnected in the guest until `phone unplug` and `plug`. Files created by a root `g80emu` in the work directory are root-owned; `chown` them back if you return to an unprivileged run.

**Android phones (2026-11-15).** `emulator/g80emu phone plug --android` passes a phone with Google's vendor id (`18d1`; other makes: `G80_ANDROID_VID=<hex>`) to the same port. The match is by vendor id only, so when the phone re-enumerates as an AOA accessory (`18d1:2d00`/`2d01`) QEMU attaches it again by itself, about 5 s later. Tested with a Pixel 3, with QEMU as root and not as root (`phone plug --full --android`; no host-side capture is needed for this phone): enumeration, the AOA switch, claiming the accessory interface and bulk transfers all worked from the guest ([docs/14 §4](14_android_auto_implementation_proposal.md)). `phone unplug` followed by `phone plug` returns the phone to its normal USB mode. Stop the host's `adb` server first (`adb kill-server`); it opens the phone.

### 4.6 The iBox screen: Home > Bluelink > Apps (2026-11-16)

On the car the iBox (the telematics unit, Android 2.3.4) draws its own 1280x720 screen and sends it to the head unit, which shows it full-screen in `AppIBox` under the head unit's status bar. The emulator has no iBox. Three stand-ins let the factory path run anyway (SHIMS R10, R11, R12, H11, M3a):

| Step on the car | Stand-in |
| :--- | :--- |
| MICOM reports "iBox modem fitted" (system variant bit `0x2`), so the home menu shows the Bluelink tile | `g80emu run <name> --micom "--sysopt 000100000002000000"` |
| User opens Bluelink > Apps. `AppHomeMenu` sends event 416, UISM calls `SetModeStatusIBOX(1, 193)` on `DHAVN_MOSTManager` | none (factory code) |
| The iBox answers over MOST with its new mode and asks for the display. UISM waits 10 s for this (`ROLLBACK IBOX_NO_RESPONSE`) | `libibox_most.so` preloaded into MOSTManager emits `ModeStatusIBOX(1, 193)` and `SystemVisibilityHU(1, 64)` |
| UISM brings `AppIBox` to the front; its GStreamer pipeline reads `/dev/video/ibox` | `libv4l2_ibox.so` preloaded into AppIBox acts as that device |
| The picture is the iBox's screen | frames written by `emulator/ibox_feed.py` into the feed disk (`g80emu run --ibox`) |

Set-up, once per overlay with the VM running: `g80emu ibox-install`. Then:

```sh
g80emu stop; g80emu run t1 --ibox --micom "--sysopt 000100000002000000"
g80emu wait
g80emu aa &                           # Android Auto; or: emulator/ibox_feed.py iphone | file <video> | test
```

Open Home > Bluelink > Apps on the VNC screen. The head unit draws its status bar over the top 93 rows, so `ibox_feed.py` keeps the picture below them.

`ibox_feed.py iphone` shows the screen of the iPhone plugged into the Mac (QuickTime USB screen mirroring through `carplay/tools/qvh`, [docs/13 §11](13_carplay_investigation_log.md)). It needs root on macOS, because the capture takes the phone away from the Mac's own drivers; while it runs, the Mac does not list the phone (Finder, Xcode, `g80emu phone plug`). The phone sends a picture only when its screen changes, and nothing while it sleeps.

`g80emu aa` (= `ibox_feed.py android`) runs a real Android Auto session with the Android phone plugged into the Mac ([docs/14 §4.2](14_android_auto_implementation_proposal.md)); no root needed. It shows a "plug in a phone" card until a phone appears, then the phone's Android Auto picture (1280x720 scaled to 1114x626 below the status bar, 15 frames/s), plays the phone's sound on the Mac, and waits for the next phone when the session ends. Touches made on the **web panel's** screen mirror (`g80emu web`) reach the phone (SHIMS H12); clicks in the VNC window do not. A touch counts only while the iBox screen is shown: the display stand-in marks the feed disk while AppIBox takes pictures, and the mark stops about 2 s after the screen is left. Without a phone, `androidauto/tools/aa_mock_phone.py --port 5279 --video <clip.h264>` plus `ibox_feed.py android --tcp 127.0.0.1:5279` tests the same path. The web panel must have been started after 2026-11-16 (it sends the touches), and `g80emu ibox-install` must have been run after that date (the mark).

Limits: for `iphone`, `file` and `test` the picture is one-way and silent. The jog dial and hard keys on the iBox screen go nowhere for all sources, because the path that carries them to the iBox on the car (MOST) is not emulated.

Findings from building this (2026-11-16):

* **Factory source is on the disk.** `rootfs/usr/src/debug/` of the unpacked firmware holds C++ source for `DHAVN_AppHomeScreen`, `DHAVN_MOSTManager`, `DHAVN_AppFramework` and `DHAVN_AppIBox`. The menu route, the event numbers and the system-variant bits above were read there, not disassembled. Look there first.
* **UISM checks who sends a MOST signal.** It accepts `ModeStatusIBOX` and `SystemVisibilityHU` only from the D-Bus connection that owns `com.dhavn.mostmanager.qtdbus`. The same signals sent from another process (`dbus-send`, a script) are ignored, which is why the stand-in is preloaded into MOSTManager itself. Qt links the system `libdbus`, so interposing `dbus_bus_register` gives a preload the process's own connection.
* **Both answers are needed.** `ModeStatusIBOX` alone stops the 10 s rollback but shows nothing; `SystemVisibilityHU` is what brings `AppIBox` to the front. Its source value must be 64 (`CSystemVisibility::DataIBox`); with 2 UISM logs `OnSystemVisibilityHU Invalid VSOURCE`. UISM logs the request as `OnHandleIBoxKey [1][193][255]`.
* **The Bluelink tile is one bit.** No file or database edit is needed: the tile follows system-variant bit `0x2` from the MICOM ([docs/11 §9](11_handoff_micom_simulator.md)). Putting the `02` in the wrong byte of the `0204` reply still boots but gives `-sv:33554432` and no tile.
* **AppIBox `stat`s the device before opening it.** GStreamer's `v4l2src` fails with "Cannot identify device '/dev/video/ibox'" unless `stat` reports a character device, so the stand-in also answers `__xstat`/`__xstat64` (as char device 81:0). A node made with `mknod` works too but is gone after a reboot (`/dev` is a tmpfs).
* **Apps run as uid `meego`, not root.** Anything a preload opens (here the feed disk) needs permissions for that user, hence the udev rule (SHIMS R12).
* **Host-to-guest video without a network.** The guest kernel has no driver for any NIC QEMU offers, and the serial console is far too slow for video. A raw IDE disk works: the host writes the image file, the guest reads the block device with `O_DIRECT` (a buffered read returns the guest's cached copy and the picture never changes). The host must open the image with `cache=writeback,file.locking=off` so both sides can use the file. The odd/even sequence number in the header keeps the guest from showing a half-written frame.
* **`AppIBox` logs `Wait on 2D Copy Blt failed`** when it comes to the front in the emulator. The picture is shown regardless; the message comes from the graphics stand-in (§4.4), not from the video path.

### 4.3 What is *not* emulated

* **BIOS → extlinux hop.** The MBR backup has no boot code, so QEMU loads the kernel directly. The kernel and `append` line still come from the overlay's own `extlinux.conf`. `vga=current` is dropped because QEMU's loader rejects it.
* MICOM MCU, MOST150 ring (OS81110), CAN (`can0`), TW9900 camera decoder (`/dev/i2c-1`), GPS, DMB, iPod auth chip, iBox telematics module, SATA SSD timing.

---

## 5. Testing a modification

### 5.1 Fast loop: push files and run them

```bash
emulator/g80emu new debloat-test
emulator/g80emu run debloat-test && emulator/g80emu wait
emulator/g80emu exec 'mount -o remount,rw /'                 # rootfs is ro, as on the car
emulator/g80emu push ./my_patch.sh /tmp/my_patch.sh
emulator/g80emu exec '/tmp/my_patch.sh'; echo "exit=$?"     # exit status passes through
emulator/g80emu exec 'reboot'; emulator/g80emu wait           # does it survive a reboot?
emulator/g80emu exec 'grep -c "fatal signal" /log_data/log/messages'
emulator/g80emu stop
emulator/g80emu rm debloat-test                               # gone, base untouched
```

`push`/`pull` use base64 over the serial line. That's fine for scripts and configs up to a few MB. Use `--sd`/`--usb` for anything larger.

### 5.2 End-user path: the SD card or USB stick

The deliverable in `docs/08` is an SD card. Test the real thing:

```bash
emulator/g80emu run update-test --sd ./build/sdcard/      # folder → FAT32 image automatically
emulator/g80emu run update-test --usb ./build/usbstick/   # console USB port instead
emulator/g80emu fatimg ./build/sdcard/ sd.img 512         # or build the image explicitly
```

The guest sees `/dev/mmcblk0p1` mounted at `/navi` with the factory fstab options, exactly as in the dash slot.

### 5.3 Snapshots inside one overlay

```bash
emulator/g80emu snap update-test before-install
# ...experiment...
emulator/g80emu snap update-test --revert before-install
```

### 5.4 Debugging

```bash
emulator/g80emu shell                          # interactive root shell (Ctrl-C to leave)
emulator/g80emu exec 'tail -50 /home/meego/.xsession-errors'
emulator/g80emu exec 'grep "fatal signal" /log_data/log/messages'
emulator/g80emu exec 'strace -f -p $(pidof UIStateManagerDaemon) -o /tmp/st & sleep 10; kill %1'
emulator/g80emu exec 'gdb -batch -ex "x/10i 0x81f0ef1" /app/bin/UIStateManagerDaemon'
```

Useful logs: `/log_data/log/messages`, `/log_data/log/Xorg.0.log`, `/home/meego/.xsession-errors`.

LG shipped **debug sources** in the rootfs at `/usr/src/debug/` (34 MB, e.g. `DHAVN_GSTAudioRouter`, `DHAVN_MOSTManager`, `micommanager_userspace`, `DHAVN_AppFramework`, `DHAVN_Upgrade`). Read them before disassembling anything.

---

## 6. Next milestone: MICOM simulator

How the boot to a black screen was debugged, as a worked example:

1. `UIStateManagerDaemon` aborted because `/app/data/uish/` did not exist (fixed in the `/rw_data` seed).
2. It then aborted with `*** buffer overflow detected ***`. `gdb` showed `__fdelt_chk` (glibc's `FD_SET` check) on fd `-1`, and `strace` showed `open("/dev/ttyAM0|3|4") = ENOENT`. These are peripheral UARTs ("front"/"rear", probably the display MCUs). With the shim's `ttyAM*` → QEMU UART links, the daemon now stays up.
3. `micommanager_userspace` still segfaults and nothing draws. The real MICOM path is **SPI → kernel `micom` driver (`/dev/micom`) → `micommanager_userspace` → D-Bus session service `com.lge.car.micom` → apps**. In QEMU the SPI probe never succeeds, so `/dev/micom` doesn't exist. On the car the MICOM reports ignition/ACC, display power, the CCP jog dial, steering keys and vehicle status, and the UI evidently waits for it.

Plan, protocol facts and open questions: **[doc 11, MICOM simulator handoff](11_handoff_micom_simulator.md)**.

---

## 7. Corrections to earlier project assumptions (found while building this)

| Earlier claim | Reality (verified) | Impact |
| :--- | :--- | :--- |
| Kernel has CDC-Ethernet + RNDIS drivers (README, docs 03/05/06/07) | `CONFIG_USB_NET_CDCETHER` and `CONFIG_USB_NET_RNDIS_HOST` are set in kernels 7.40–7.63 but **absent from 7.65**, the default `extlinux` entry. `/lib/modules/…7.65…/` has no `cdc_ether.ko`/`rndis_host.ko`. Only `usbnet`, `smsc95xx`, `mcs7830`, and MCCI `mccicdcncm_net` remain. | USB tethering / LTE / Wi-Fi bridge plans need either a rebuilt `cdc_ether`/`rndis_host` for 7.65 (no `CONFIG_MODVERSIONS`, so vermagic is the only gate) or an SMSC95xx/MCS7830-based adapter. **Test this in the emulator first.** |
| Adapter "gets an IP via DHCP" (doc 07) | No DHCP client in the rootfs (`dhclient`, `udhcpc`, `dhcpcd` all absent). | Repair package must ship a client or set a static IP. |
| `ssh meego@<headunit-ip>` (README §8) | `sshd_config`: `AllowUsers meego@172.16.0.101`, `PermitRootLogin no`. | The laptop must be `172.16.0.101` (or the installer must change `sshd_config`). |
| QEMU `-net nic,model=e1000` gives SSH (old §2.2) | The kernel has no PCI NIC drivers at all. | The emulator uses the serial console instead. |
| "Syslinux boots natively" (old §2.3) | `mbr.bak` has an empty boot-code area, so there's no MBR to chain into. | Direct kernel boot, with params taken from the disk. |
| `docker --platform linux/386` (old §3.2) | Untested; Docker isn't installed here. Full-system QEMU makes it unnecessary. | Dropped. |

---

## 8. Troubleshooting

### `/log_data/log/log.log` stays empty: syslogd died at boot (found 2026-11-15)

Symptom: `ps` shows `/sbin/syslogd -m 0` with a `[syslogd] <defunct>` child for the first five minutes, then no syslogd at all; `log.log` and `messages` stop at the previous boot.

Cause, a race in the factory boot:

1. `rc.sysinit` (line 180) runs `/bin/nice -n 20 /sbin/syslogd -m 0`. sysklogd forks; the child writes `/var/run/syslogd.pid`, then runs `init()`, and only at the end of `init()` installs its `SIGHUP` handler and signals the parent to exit. The parent waits in `sleep(300)`.
2. `DHAVN_logrotate` (rc5 `S99logrotate`) runs `/bin/kill -HUP \`cat /var/run/syslogd.pid\`` as soon as it starts (seen with `strace`; it is the `postrotate` line of `/etc/logrotate.d/DH_logrotate`).
3. If that `SIGHUP` arrives before the handler exists, the default action kills the child. The parent sleeps out its 300 s and exits. Nothing restarts syslogd.

On a boot where the logger survives, `messages` shows `syslogd 1.5.0: restart.` twice within a second: the start and the HUP. Reproduced on demand by starting syslogd and sending `SIGHUP` the moment the pid file appears. It became frequent after the GL stand-in (§4.4), because all apps now start and the nice-19 logger gets little CPU under TCG.

Fix in the test bench: `g80emu wait` runs `g80emu logfix`, which restarts syslogd when it is dead (SHIMS 5.3). Run `g80emu logfix` by hand if you did not use `wait`.

Do not trace a daemon in the foreground from `g80emu exec` (`strace -f syslogd`, `strace -f DHAVN_logrotate`): the command never returns, Ctrl-C does not reach it, and the serial shell is lost until the VM restarts. Put it in the background and kill `strace` afterwards.

### The jog dial does nothing for a whole boot (found and fixed 2026-12-22)

Symptom: touch works, but no jog step reaches any screen until the next restart. `log.log` has
`CInputListener: Could not open input rotary device!` from MOSTManager, and `ls -l /proc/$(pidof UIStateManagerDaemon)/fd`
shows no `/dev/input/event*`.

Cause: `UIStateManagerDaemon` and `DHAVN_MOSTManager` open `/dev/input/micom/rotary_encoders` **once**, when they start.
The emulator makes that device from a Python program (`g80-jogd`), which used to race the X session. On a slow boot it came
at 6.5 s instead of 3 to 4 s and lost. The car cannot have this: its kernel driver makes the device.

Fix: `g80-jogd-wait` holds runlevel 5 until the device is there, at most 15 s. Checked with `g80-jogd` delayed by 8 s: both
programs still had the device open. **An overlay made before this date needs it once:** `g80emu run <name>`,
`g80emu wait`, `g80emu fixup`, `g80emu stop`; then take again any snapshot that your tests revert to
(`tests/emulator_e2e.sh` refuses an overlay without it).

### The first text of an app takes 10 seconds and more: no font cache (found 2026-12-28)

Reported by [stevegf3675](https://github.com/VladislavEkimtcov/g80-platform/issues/1) on 2016 Genesis firmware.

Symptom: on a fresh overlay CarPlay (any app that draws text through GTK or cairo's "Sans") stays blank for 10 to 30 s at
**every** start. It does not answer the launcher meanwhile, so a BACK closes it.

Cause: fontconfig 2.8 looks for its cache in `/var/cache/fontconfig` and `~/.fontconfig`. A new unit has neither. Apps run as
`meego`, who cannot write the first; their home is on the FAT card, where fontconfig cannot make its lock (a hard link). So
each start reads all fonts again. Measured in the emulator, first text as `meego`: 18 to 29 s without the cache, 0.1 s with it.
fontconfig 2.8 knows neither `XDG_CACHE_HOME` nor a variable for the cache folder, so an environment variable does not help.

Fix: the installer (v9, system 1.17.1) runs the unit's own `fc-cache` as root. On a unit installed before that:
`emulator/g80emu exec 'umask 022; HOME=/nonexistent fc-cache' 60`, once. The `HOME` matters: with a good cache in `~/.fontconfig`
(UISM starts the installer with `HOME=/home/meego`, and any GTK program run there leaves one) `fc-cache` says "succeeded" and
makes no `/var/cache/fontconfig`; the first installer v9 did just that on such a unit (found by the test on 2026-12-28).

Not seen on a car: the install card's own screens are GTK as root, which makes the cache as a side effect. For the same reason
a snapshot taken after such a run hides the problem; `tests/emulator_e2e.sh` therefore removes the cache first.

| Symptom | Fix |
| :--- | :--- |
| `wait` times out but `shot` shows a booted console | Run `wait` again. Each connection sends Ctrl-C to clear half-typed input left over from boot. |
| `qemu: invalid 'vga=' kernel parameter` | Already handled (`vga=current` is stripped). Check custom `--append` values. |
| `PCI: slot 2 ... in use by e1000` | Already handled (`-nic none`). |
| `overlays exist ... depend on base.img` on `build` | Rebuilding invalidates overlays; `g80emu rm` them first. |
| X log: `(EE) No devices detected` | The VGA must stay at PCI `00:02.0` to match `BusID "0:2:0"`. |
| Ports 4555–4559 / 5907 busy | Set `G80_SERIAL_PORT`, `G80_MON_PORT`, `G80_VNC_DISPLAY`. |

---
*Maintained by the G80 Community Software Repair Working Group.*
