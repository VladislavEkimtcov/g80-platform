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

The payload images (`rootfs.img`, `boot.img`, `vr.img`, `update.tar`, `IBOX.tar`) in that update are wrapped in an OEM AES-128 keystream container (16-byte counter blocks, a trailing `TER` footer). `vr.img` is the exception — it is not encrypted.

### 2. The packaging key is already in your own copy — we don't ship it

The AES packaging key is **not an online secret the manufacturer withholds**. Everything needed to produce it travels inside the official navigation updater that comes with the update you downloaded — the `AppUpgrade` program, part of the `AppNavi` update set, the same program the car itself runs to apply an update. The updater carries the key material in an embedded `genesis.keystore` resource and reconstructs the key locally, with no network call, every time it unpacks an update. Because the updater does this entirely offline from data it already contains, the key is recoverable from your own copy of software you already possess — you are not breaking into anything held elsewhere.

You have at least two copies of that updater:

* in the official update you downloaded for your own car (`AppUpgrade` sits at the root of the extracted update), and
* on your own vehicle's filesystem, where the on-unit updater lives at `/app/bin/AppUpgrade` — so you can recover the key from the car you own rather than from the download, if you prefer.

**What the updater does, in principle — so you know what to look for.** This is a cleanroom sketch of the *mechanism*, not its constants: enough to recognize the code in your own `AppUpgrade`, not a recipe to paste. Two points save an agent from a wrong assumption that leads nowhere:

* **The key is derived at run time, not stored.** You will not find the 16-byte AES key lying in the binary, and `genesis.keystore` is not the key in disguise — it is input to a computation. Grepping the updater for a key-shaped constant is wasted effort; the interesting code is the routine that *produces* the key before any image is unpacked.
* **The derivation is an RSA unwrap in the public direction.** Everything needed is carried inside one fixed-size Qt resource — the keystore — and the key falls out of an RSA operation run with the *public* key (`C^e mod N`, not a private-key decrypt), yielding a PKCS#1 v1.5 message whose tail is the AES key. The "secret" is obfuscation, not real asymmetric secrecy: it is all inside the resource you already hold, which is why it is recoverable offline from your own copy. The structures involved, by size — these are landmarks to confirm you are reading the right bytes; **their locations within the resource are not given here**, you find those by reversing your own copy:
  * the **keystore** resource itself — a Qt resource, **131,072 bytes (128 KB)**;
  * a **ciphertext** blob inside it — **512 bytes (`0x200`)**;
  * the **RSA key** that unwraps it — a **2048-bit** modulus with the usual **`0x10001`** public exponent;
  * the RSA output — a standard **PKCS#1 v1.5** block (`00 01 FF … FF 00`) whose final **16 bytes** are the key;
  * the **AES packaging key** itself — **128-bit (16 bytes)**, a fixed constant reused for every unpack.

So, concretely, in your own updater look for: the code that loads that keystore resource — the routines involved tend to carry names to do with *decryption* and *key* retrieval, which is where to start reading; a bignum / RSA implementation in use (the OEM build links a common embedded-TLS library whose RSA and PKCS#1 routines are recognizable by their symbol names); and the point where a 16-byte result is handed to the AES counter-keystream routine from step 3. The locations of each field inside the keystore, and the key value itself, you recover by reversing your own copy — those specifics are not published here.

This repository deliberately contains **none** of it: not the key, not `genesis.keystore`, not a decryptor. We do not publish a copy-paste cracker — the point here is provenance and lawfulness, not a turnkey tool. Whatever you recover from your own updater is OEM material and stays yours alone: keep it off this repository, public gists, issues, and any redistribution.

### 3. Decrypt, then restore to raw images

The payload images go through **two** layers — decryption and then Partclone — and you have to unwrap both, in that order. This catches people out: a decrypted `rootfs.img` is still not a mountable filesystem.

1. **Decrypt the container.** `rootfs.img`, `boot.img`, `update.tar` and `IBOX.tar` are wrapped in the AES-128 keystream described above (16-byte counter blocks, trailing `0x4024`-byte `TER` footer): XOR each file against the keystream and drop the footer. `vr.img` is the exception — it is **not** encrypted, so skip this layer for it.

2. **Restore the Partclone image.** What decryption gives you for `rootfs.img`, `boot.img` and `vr.img` is **not** a raw ext4 filesystem — it is a [Partclone](https://github.com/Thomas-Tsai/partclone) image (the `v0001` format: an 8-byte `BiTmAgIc` delimiter followed by a block-allocation bitmap, with only the used blocks stored). Run `partclone.restore` on each to reconstruct the bit-exact raw ext4 disk image. **This is the step that turns a decrypted `rootfs.img` into the `rootfs_raw.img` that `g80emu build` consumes** — loop-mounting or `debugfs`-ing the decrypted file directly will fail, because it is Partclone-wrapped, not a filesystem. (`vr.img` is plain Partclone — no decrypt, just restore. `update.tar` and `IBOX.tar` are ordinary tar archives once decrypted, not Partclone, and are not needed to boot the emulator.)

3. **Lay out the tree.** `g80emu build` reads the raw images from `images_raw/`, and a few commands also read individual files from an unpacked `rootfs/` tree (e.g. `rootfs/usr/share/zoneinfo/...`; on macOS, extract files from `rootfs_raw.img` with `debugfs`, since ext4 will not mount). So arrange `$G80_FW_DIR` like this:

```
<G80_FW_DIR>/images_raw/boot_raw.img      # boot.img:   decrypted, then Partclone-restored
<G80_FW_DIR>/images_raw/rootfs_raw.img    # rootfs.img: decrypted, then Partclone-restored
<G80_FW_DIR>/images_raw/vr_raw.img        # vr.img:     (already plain) Partclone-restored
<G80_FW_DIR>/rootfs/…                     # rootfs_raw.img extracted to a browsable tree
```

The key, the decryptor, and the decrypted images all stay on your machine. This repo intentionally contains none of them.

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
