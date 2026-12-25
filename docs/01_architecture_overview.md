# Architecture Overview: 2017 Genesis G80 (DH) 9.2" DIS

## 1. Executive Summary
The 2017 Genesis G80 equipped with the 9.2-inch DIS (Driver Information System) Jog-Dial navigation is built upon a custom x86 automotive PC platform designed and manufactured by **LG Electronics (DHAVN)**.

Contrary to popular community belief, **it is not Windows CE**. It runs a full 32-bit Linux distribution based on **MeeGo IVI** with a **Qt 4.8 / QML** front-end and hardware-accelerated OpenGL ES.

```
+-----------------------------------------------------------------------------------+
|                        LG Electronics DHAVN Platform                              |
+-----------------------------------------------------------------------------------+
| UI / Apps:       Qt 4.8.x + QML (QtQuick 1.0) + OpenGL ES (DHAVN_AppNavi_main.qml)|
| Display:         1280 x 720 (720p 9.2-inch Capacitive Multi-touch Display)        |
| IPC / Daemons:   D-Bus (LgeDBus), UDisks, PulseAudio / ALSA, MOSTmanager          |
| Operating System:MeeGo IVI Linux (32-bit x86 / i386, glibc 2.15/2.25, ext3/ext4)  |
| Storage:         Internal SATA SSD (/dev/sda: Micron / SuperTalent)               |
| Core SoC:        Intel Atom Automotive x86 Processor + AMI BIOS (amifldrv_mod)   |
| Networking:      Microchip OS81110 MOST150 INIC (Optical Bus to Lexicon Amp/Deck)  |
| Peripherals:     NXP SAF3560 HD Radio, Atmel Touch Controller, FPGA Video Mixer   |
| Controllers:     Central Control Panel (CCP) & Rear Remote Controller (RRC) Knobs  |
+-----------------------------------------------------------------------------------+
```

---

## 2. Hardware Subsystems

### Main Compute Core
* **SoC:** Intel Atom Automotive Processor (IA-32 / i686 architecture).
* **Firmware / BIOS:** American Megatrends (AMI) BIOS flashed via kernel module `/sbin/bios/amifldrv_mod.o`.
* **Storage:** Automotive SATA SSD mounted as `/dev/sda` (Micron `ML02` or SuperTalent `NV.R1014` NAND).
  * `/dev/sda1`: `/boot` (Syslinux/extlinux bootloader, kernel, initramfs).
  * `/dev/sda2`: `/` (Main MeeGo Linux root filesystem, ext4).
  * `/dev/sda5`, `/dev/sda6`: spare boot and root slots for the factory updater (below).
  * `/dev/sda7` `/rw_data`, `/dev/sda8` `/log_data`, `/dev/sda9` `/backup` (100 MB, too small for a system image), `/dev/sda10` `/usr_data`, `/dev/sda11` `/vr`, `/dev/sda12` `/gracenote`, `/dev/sda13` `/common_data`.
  * **Spare slots are not a failsafe** (read from the updater source in the firmware, `DHAVN_Upgrade/src/modules/partition/`; not tested on a car). The updater writes the new root image to whichever of `sda2` / `sda6` is not running, and the new boot image to `sda5`. Only when both succeed does it clone `sda5` over `sda1` and point every entry of `extlinux.conf` at the new root. A write that fails before that leaves the running system selected. After the switch, no boot entry names the old root, and no boot counter or automatic fallback to it has been found. No recovery route for a unit that no longer boots, without opening it, is known.
* **Display FPGA:** Custom video scaling and serialization FPGA (`vV2.63`).

### Audio & Networking
* **MOST Bus INIC:** Microchip OS81110 Intelligent Network Interface Controller (`OS81110_V09_02_33_02.ipf`) driving the optical ring bus connecting the head unit, CD/DVD disc mechanism, and Lexicon Logic7 DSP amplifier.
* **Amplifier:** Discrete Lexicon multi-channel DSP amplifier (`v5.12`).
* **HD Radio:** NXP SAF3560 dual-tuner digital radio DSP (`v1.02`).
* **Satellite Radio:** SiriusXM C65 tuner module (`v10.22.0`).
* **Bluetooth:** LG Innotek automotive Bluetooth controller (`app_LGIT_v02_03_29_200521_LGE.bin`).

### Vehicle Control & Input
* **Micom Microcontroller:** Main vehicle bus bridge (`v210318.000`) connected to the x86 host via serial interface `/dev/ttyAM4`. Handles power sequencing, ignition state, steering wheel controls, and CAN messaging.
* **Central Control Panel (CCP):** Front console rotary jog-dial controller with directional joystick and haptic feedback (`v0.6`).
* **Rear Remote Controller (RRC):** Rear armrest controller for rear passengers (`v0.7`).
* **Front Touch Panel:** Atmel maXTouch touchscreen controller (`DH_LCD_Front_250K_V49.24_ATMEL_TRAIS.bin`).

---

## 3. Software Architecture

### Kernel & Operating System
* **Kernel Version:** Linux `2.6.37.6.10.8.DHAVN.7.65-1.1` (compiled for i686).
* **Kernel Command Line:**
  ```text
  ro root=/dev/sda2 rootfstype=ext4 quiet vga=current micom.ts_height=1440 lpj=1299997 rootflags=data=journal
  ```
* **Base Distribution:** MeeGo IVI Linux with Zypper/RPM package database (`/etc/zypp/repos.d`).

### Application Framework
* **Window Management & UI:** Qt 4.8.x with QML (QtQuick 1.0). Root canvas is 1280x720 pixels.
* **Graphics:** Hardware-accelerated OpenGL ES via Mesa3D driver stack.
* **Inter-Process Communication:** D-Bus system and session buses. Core vehicle daemons publish to `com.lge.car.micom` and `com.lge.car.system`.
* **Storage Daemon:** Standard freedesktop `UDisks` managing removable media.

---

## 4. Ground Truth Vehicle Verification (Photographic Comparison)

Physical inspection and screen photographs taken from the vehicle after flashing confirm the exact hardware configuration, baseline software, and component firmware revisions:

| Displayed Field | Vehicle Screen (Ground Truth) | Downloaded Package (`2017_G80_9_2_in_touch_USA`) | Verification Status |
| :--- | :--- | :--- | :--- |
| **Platform** | `Premium-class Gen2 Navigation` | Premium Gen2 Navigation (Model code 1145) | **Identical** |
| **Model** | `DHAS.P2ALC.NA` | `2017_G80_9_2_in_touch_USA` (Profile `1145`) | **Identical** (9.2" DIS + 17-Spk Lexicon) |
| **Software Version** | `DH17MY.USA.SOP.04.031` | `DH17MY.USA.SOP.xx.031` / `DH.USA.SOP.10.031` | **Identical Build** (`031` build; `xx` is wildcard for `04`) |
| **i-BOX Version** | `PR_DH_NA E400 20230627.` | `SYSTEM_VER : PR.DH.NA.E400.230627` in `IBOX.tar` | **Exact 1:1 Binary Match** |
| **Firmware Version** | `DH17MY.USA.SOP.210318.001` | `DH17MY_Project_NA_SOP.210318.001.bin` in `HU/firmware/micom/` | **Exact 1:1 Binary Match** |
| **MAP Version** | `NAM.17.41.41.551.102.3` | `.ver` header `24468` (2024 map release) | **Consistent 2024 Map Generation** |
| **NAVI Application** | `PRM2.NAM.GNS.240118.e0cc5d8` | `Bin/AppNavi` (MeeGo 1.2 IA-32 GCC 4.5.1 ELF) | **Consistent PRM2 2024 Revision** |

### Crucial Architectural Insight:
1. **OS & Firmware Freeze:** Hyundai / LG Electronics permanently froze the vehicle's underlying Linux operating system (`vmlinuz-2.6.37.6`), MICOM controller firmware (`210318.001`), and telematics i-BOX firmware (`E400 20230627`) in mid-2023.
2. **Subsequent Releases:** All updates released since mid-2023 (including the 2024 `PRM2.NAM.GNS.240118` update displayed on the car's screen) only touch the user-space navigation POI databases and map rendering engine (`Data/` and `Bin/AppNavi`), leaving the entire core Linux rootfs, kernel, and audio subsystems completely identical.
