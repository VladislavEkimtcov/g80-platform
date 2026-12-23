# Handoff: MICOM Simulator for the QEMU Test Bench

> **Status (2026-11-11, session 3):** milestones 1–4 done. The UI draws, reaches the home screen, and is driven from the web car panel (`g80emu web`): jog dial, hard keys and touch (§8). Next: live car-state MICOM events (ACC/IGN/gear/day-night/volume), English language reply, regression check.
> **Prerequisite reading:** [doc 10, Firmware Emulation Guide](10_firmware_emulation_guide.md), sections 1, 4 and 6.
> **Goal:** the emulated head unit draws its home screen, and a developer can drive it (jog dial, steering keys, ACC/ignition) from the Mac keyboard. That unlocks UI-level testing of the Android Auto, DTS and telematics repairs.

---

## 1. Where things stand

Boot chain in QEMU today:

```
kernel 7.65 ✅ → rc.sysinit ✅ → runlevel 5 ✅ → Xorg (vesa, 1280×720) ✅ → dhavn_wm ✅
→ UIStateManagerDaemon ✅ (stays up) → apps ✅ (TrackerExtractor, VideoThumbNailer start)
→ micommanager_userspace ❌ SIGSEGV → home screen ❌ (black)
```

* **Working environment** (built and verified): `emulator/g80emu`. Base image at `~/Downloads/NaU/g80_emu/base.img`. Overlay `t1` exists with snapshot `clean-boot`.
* **Shim note:** `emulator/shim/99-g80emu-micom.rules` had a comment-only fix after the current `base.img` was built. Rules are identical, so no rebuild is needed, but the next `g80emu build` picks it up.
* **Where the UI stops:** `micommanager_userspace` (D-Bus-activated) crashes because `/dev/micom` does not exist. On the car the MICOM reports power/ACC state, display on/off, variant/country, CCP jog dial and steering keys. Without it the UI never leaves its pre-display state.

Resume in one minute:

```bash
cd g80-platform
emulator/g80emu run t1 && emulator/g80emu wait
emulator/g80emu exec 'grep "fatal signal" /log_data/log/messages | tail -3'
emulator/g80emu exec 'ls -la /dev/micom; ls /sys/module/micom/parameters/'
```

---

## 2. Verified facts (with sources)

All paths below are inside the unpacked rootfs: `~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs/`.

### 2.1 Architecture of the MICOM path

```
 MICOM MCU ══SPI══ kernel driver "micom" (built-in, CONFIG_LGE_MICOM=y)
                     symbols: micom_spi_probe, micom_chardev_read/_write, micom_read_wait,
                              micom_fixed_read_size, micom_variant_country_read, micom_dhavn_hw_version_read
                     → char device /dev/micom      → sysfs /sys/module/micom/parameters/*
                                                     /sys/class/misc/micom/device/last_boot_state
                   ↓ open("/dev/micom", O_RDWR)
 /app/bin/micommanager_userspace          (source: /usr/src/debug/micommanager_userspace/)
   D-Bus SESSION bus service "com.lge.car.micom"
   activated by /usr/share/dbus-1/services/com.lge.car.micom.service
   objects: / (MicomAudioControl, MicomRadioControl), /PowerManagement, /SysInfo,
            /System, /Lcd, /Tmc, /Dtc, /Dab
                   ↓ D-Bus
 UIStateManagerDaemon, AppSettings, AppRadio, AppMediaPlayer, …
```

* Debug **symbols** for gdb: `/usr/lib/debug/app/bin/micommanager_userspace.debug` (5.3 MB) and `UIStateManagerDaemon.debug`. The guest has `gdb`.
* **Not MICOM:** `/dev/ttyAM0` and `/dev/ttyAM3` are the "front"/"rear" UARTs in `UIStateManagerDaemon` (strings `Uart m_front_fd open Success`, `Uart m_rear_fd open Success`). They're probably the display/touch MCUs (`update/HU/firmware/DH_LCD_Front_*`, `DH_LCD_Rear{L,R}_*`). `/dev/ttyAM4` appears next to upgrade-status strings. The shim already maps them to QEMU UARTs (tcp 4557/4558/4559). Leave them silent unless something needs them.

### 2.2 Wire protocol (from `src/comm_interface/spi_comm_thread.cpp`, `src/msg_processor.cpp`)

```
 frame := cmd_hi cmd_lo len_hi len_lo payload[len]          (big-endian, no checksum, no STX/ETX)
```

* Reader: blocking `read(fd, buf, 2048)`, appended to a buffer and split by `tokenize()` (`len = (b[2]<<8)|b[3]`, frame = `len+4`). **Partial and coalesced reads are handled**, so a byte stream (UART/pty/socket) can replace the SPI char device.
* `read() <= 0` ends the reader thread for good ("(FATAL)SPI Read Thread Broken" in syslog), so the simulator must never close the stream.
* Direction: `cmd & 0x8000` = response from MICOM to a host request with the same low bits (`expectCmd = cmd | 0x8000`).
* Events: `(cmd & 0x0300) == 0x0300` = unsolicited event from MICOM. `0x8610`, `0x8613` and `0x8620` are also treated as events.
* Command table: `src/micom_manager_table.cpp` (285 lines, about 90 entries). Each entry is `{command, data_size (0 = variable), bus_index, cmd_name_index, need_response}`. `g_BusDefinition[]` maps `bus_index` to the D-Bus service/interface/method that receives incoming data. Example: `0x0110` Audio Main CH change, `0x0113` Audio Volume, `0x0111`/`0x8111` Audio Sub CH request/response.
* Special case: `0x8310` with 2-byte payload is translated into a source-type event (`msg_processor.cpp:289`).
* LG had a simulator build: with `_SIMULATION` defined, `main.cpp` connects to the Unix socket `/tmp/ywpark_udsock` instead of opening `/dev/micom`. The shipped binary is the non-simulation build (it calls `open("/dev/micom")`).

### 2.3 Other MICOM inputs consumed at boot

| Consumer | Reads | Notes |
| :--- | :--- | :--- |
| `/etc/rc.d/rc.sysinit` | `/sys/class/misc/micom/device/last_boot_state` | Missing in QEMU; `[ -eq 1 ]` errors harmlessly. |
| `rc.sysinit` | `/sys/module/micom/parameters/car_type`, `dh_car_model` | CarPlay/mdnsd decisions. |
| `UIStateManagerDaemon` | `/sys/module/micom/parameters/country` | Variant/region. |
| kernel cmdline | `micom.ts_height=1440` | Proves built-in params can be set with `micom.<param>=…` (use `g80emu run --append`). |

---

## 3. Proposed design

### 3.1 Guest side: give `micommanager_userspace` a `/dev/micom` that is a byte stream

Recommended: a **5th UART on PCI** dedicated to MICOM.

1. `g80emu run`: add `-chardev socket,id=micom,host=127.0.0.1,port=4560,server=on,wait=off -device pci-serial,chardev=micom`. The ISA COM1–4 are all used; `8250_pci.ko` ships and udev should autoload it, giving `ttyS4` (kernel `CONFIG_SERIAL_8250_NR_UARTS=5`).
2. Shim udev rule: `KERNEL=="ttyS4", SYMLINK+="micom", MODE="0666", RUN+="/bin/stty -F /dev/ttyS4 raw -echo -ixon -ixoff -icrnl -opost"`. **Raw mode is essential**, or the tty layer mangles `0x0a`/`0x0d`/`0x11`/`0x13`/`0x03` bytes.
3. Check the binary doesn't `ioctl()` on `/dev/micom` (look in `src/` and in `strace`). If it does, a tty will return `ENOTTY` for the custom ioctls, and those need handling or patching in the shim.

Fallbacks if the PCI UART misbehaves:

* Reuse COM4 (`ttyS3`, currently `/dev/ttyAM4`) for MICOM if ttyAM4 turns out to be unimportant.
* In-guest bridge: `python2.6` ships in the rootfs. A small script can create a pty, symlink its slave to `/dev/micom`, and relay to a QEMU UART. This adds a moving part, so it's less preferred.

Keep these within the shim rule (doc 10 §4.1): only stand in for missing hardware, never patch LG application logic.

### 3.2 Host side: `emulator/micom_sim.py`

Standard library only, run with `python3 -I`.

* Connects to tcp 4560 and keeps the connection open forever (see 2.2: EOF kills the reader thread).
* **Codec:** frame encode/decode per 2.2.
* **Command table:** parse `micom_manager_table.cpp` and the `g_CmdNameTable` at build time, or hand-port to a Python dict with names, for readable logs.
* **Behaviour:**
  1. Log every host→MICOM frame as `name(cmd) payload` (the first deliverable is a trace of what the UI asks for at boot).
  2. Auto-reply to every `need_response=true` request with `cmd|0x8000` and a plausible payload (zeros, then refine).
  3. Boot script of events: ACC on, ignition state, display on, variant/country, time. Derive the exact event commands from `src/objects/powermanagement.cpp`, `system.cpp`, `lcd.cpp` and `sysinfo.cpp`, plus whatever the UI waits on (`UIStateManagerDaemon` + its `.debug` symbols).
  4. **Interactive mode:** keyboard → jog dial left/right/push, back, home, steering keys. Find the key-event command IDs in the table (event range `0x03xx`).
* Integrate as `g80emu micom [--script file]` so it starts alongside `run`.

### 3.3 First experiment (cheap, answers the biggest unknown)

Before writing the simulator, just give the daemon a `/dev/micom` and see how it behaves with silence:

```bash
# in the guest, as a quick manual test (no rebuild):
emulator/g80emu exec 'ln -sf /dev/ttyS3 /dev/micom; stty -F /dev/ttyS3 raw -echo -ixon -icrnl -opost; \
  pkill -f micommanager_userspace; sleep 5; pidof micommanager_userspace; \
  grep -E "MMus|micom" /log_data/log/messages | tail -20'
nc 127.0.0.1 4559 | xxd          # on the Mac: watch what it sends to "MICOM"
```

This shows whether the segfault was purely the missing device (`main.cpp` calls `exit(1)` on open failure, so the SIGSEGV may come from elsewhere; check with gdb and the `.debug` file), and what requests go out first.

---

## 4. Milestones / definition of done

1. `micommanager_userspace` stays up, and `dbus-send --session … com.lge.car.micom` introspection works.
2. Boot trace: a log of every MICOM command the stack sends from power-on to idle, with names.
3. **Home screen visible** in `g80emu shot` at 1280×720.
4. Jog dial and back/home from the Mac keyboard move focus in the UI.
5. `docs/10` §1 table updated; `docs/11` marked done; a regression check added (boot, then assert no `fatal signal` in `/log_data/log/messages` and a non-black screenshot).

---

## 5. Open questions

* Does `micommanager_userspace` use `ioctl()` or `poll()` semantics on `/dev/micom` that a tty can't satisfy?
* Does the kernel `micom` driver expose `/sys/module/micom/parameters/*` without a successful SPI probe? Check in the guest. If not, `car_type`, `dh_car_model` and `country` reads fail.
* What does `UIStateManagerDaemon` wait for before mapping the first screen: a D-Bus signal from `/PowerManagement` or `/Lcd`, or a MICOM-originated event?
* Are `ttyAM0`/`ttyAM3` (front/rear UARTs) also gating the display? If the screen stays black with MICOM simulated, look there next (the LCD/touch MCU protocol, ATMEL firmware in `update/HU/firmware/`).
* The touch input path: the real touchscreen comes through MICOM (`xorg.conf` "LG IVI MICOM Touchscreen", `micom.ts_height`). QEMU's `usb-tablet` may suffice for clicks, but the factory mtev config expects a MICOM-tagged device.

## 7. Session 2 results (2026-11-11)

### 7.1 How to run

```bash
emulator/g80emu run t1                                # also starts the sim, before boot (findings.md F11)
emulator/g80emu micom log                             # follow $RUN/micom.log
emulator/g80emu shot                                  # in another terminal, after ~60 s
echo "send 8395 01" | nc -w1 127.0.0.1 4561           # inject a frame (control port = MICOM port + 1;
echo "reply 0293 01" | nc -w1 127.0.0.1 4561          #   4561 on instance 1, see `g80emu micom status`)
```

* `g80emu run` now adds `-chardev socket,…,port=4560 -device pci-serial` → guest `ttyS4`. The shim rule maps `ttyS4` → `/dev/micom` and puts it in raw mode.
* **base.img predates this rule.** Overlay `t1` got it by hand (rootfs remounted rw, rule copied in). Any new overlay needs `g80emu build` first (or the same manual copy).

### 7.2 Answers to the open questions

* No `ioctl()`/`poll()` on `/dev/micom`: `main.cpp` uses only `open`/`read`/`write`. A raw tty works.
* The old SIGSEGV was Qt teardown after `exit(1)` on the failed `open("/dev/micom")`. Purely the missing device.
* `/sys/module/micom/parameters/*` exist without an SPI probe (all 0 except `ts_*`, `readsize=128`).
* **Correction to §2.2:** `tokenize()` emits only **one frame per `read()`**. Coalesced frames stall until more bytes arrive, so the sim paces its writes (`--pace`, default 30 ms).
* UISM gates the UI on the **power status in the boot-type reply**. All-zero replies mean "Normal Power Off", which leads to AppStandBy (a black, mapped full-screen window).

### 7.3 Wire map of the Ask requests (verified by calling each D-Bus method)

| D-Bus (`/SysInfo` unless noted) | cmd | reply layout (decoded from UISM disassembly) |
| :--- | :--- | :--- |
| AskSysBootType | `0201` | b0 boot type (7 special), **b1 power: 0 NormalOff, 1 NormalOn, 0x10 LogicOff, 0x11 LogicOn** |
| AskSysLastStatus | `0202` | b1: 0x02 IGN, 0x04 RearMonL, 0x08 RSE lock, 0x10 RearMonR, 0x20 front backlight. b2: 0x01 ACC, 0x02 ALT, 0x08 parking |
| AskSysVersion | `0203` | ? |
| AskSysOption | `0204` | ? (UISM complains on size 0) |
| AskHDRadioVersion / AskAMPVersion | `0205` / `0206` | ? |
| AskLcdSetInfoValue (`/Lcd`) / AskRTCInfo (`/System`) | `0290` / `0291` | ? |
| AskLanguageInfoValue | `0293` | language code; 0 = Korean (observed) |
| AskBTMACAddr | `029f` | ? |

| ResetHWPeripheral (`/System`, `array:byte:0,0`) | `0164` | payload `00 00`. The factory updater's reboot (DHAVN_Upgrade `Reboot::dbusReset`) and MOSTManager's reset timer. The real MICOM resets the unit; `micom_sim.py --mon-port` resets the VM (probed 2026-12-01) |

Other requests seen at boot, still unnamed: `0160` (HW power key ctl, payload `b0`), `0185`, `0180`, `0195` (35 bytes), `0197`, `019a` (every 5 s, payload `64`: **the CPU watchdog kick** from UISM's `CPUWDTThreadSPI` thread, 2026-12-01; it stops when UISM deadlocks, and `micom_sim.py` then resets the VM, SHIMS M8), `0212`, `0294`, `029d`, `02a3`, `1111`.

The `CMD_*` values guessed from disassembly of micommanager's `LgeDBus_*` methods were **wrong** (the `.debug` symbol ranges don't line up). Map by probing instead: `dbus-send … com.lge.car.micom /SysInfo …LgeDBus_X` and watch the sim log.

### 7.4 Next steps

1. **Language:** find the English (US) code for `0293` (UISM string "language value from Micom is %1"), so the disclaimer and home screen render in English.
2. **Input:** the guest has **no input devices at all** (`/proc/bus/input/devices` is empty), so the QEMU `usb-tablet`/`usb-kbd` aren't bound. Check USB HCD/HID modules. On the car, touch and the jog dial come from the kernel `micom` driver (`/dev/input/micom/rotary_encoders`, Xorg "LG IVI MICOM Touchscreen"), which never probed here. Options: get usb-tablet working for clicks, or create a uinput device in the guest (`/dev/uinput` exists) fed from the host.
3. Press "Agree", reach the home screen, then take the milestone-3 screenshot and add the regression check (milestone 5).
4. Fill in the remaining reply layouts (`0203`, `0204`, `0290`, `0291`) as screens surface their needs.

## 8. Session 3 results (2026-11-11): input and the web car panel

**Status:** milestones 3 and 4 done. The home screen is reachable ("Agree" by touch), and the CCP jog dial, hard keys and touch all drive the UI from a browser page.

### 8.1 How to run

```bash
emulator/g80emu run t1            # terminal 1 (starts the MICOM sim too)
emulator/g80emu micom log         # terminal 2 (MICOM traffic)
emulator/g80emu web               # terminal 3 → http://127.0.0.1:8080/  (--bind 0.0.0.0 for an iPad)
open vnc://127.0.0.1:5907         # head-unit screen; put the panel beside it
```

In the VNC window a click is a touch, the scroll wheel turns the CCP dial, right button + scroll turns the RRC dial, and middle button + scroll turns the HU tune knob. The panel's "Screen mirror" toggle shows the screen in the page (polled screendumps) and accepts touches, so one page on a tablet is enough.

### 8.2 How the car's controls reach the UI (verified)

The keys don't travel over `/dev/micom`. On the car the kernel `micom` driver creates three evdev devices with vendor `0x016e` (product 1 touchscreen, 2 buttons, 3 rotary encoders). `/lib/udev/is_micom` + `10-micom.rules` link them as `/dev/input/micom/{touchscreen,buttons,rotary_encoders}` and tag them for Xorg (`90-micom.conf`).

| Control | Path on the car | Emulator stand-in |
| :--- | :--- | :--- |
| Hard keys (CCP buttons, CCP tilt/push, HU face, SWRC, RRC) | `micom_buttons` evdev → Xorg CoreKeyboard → **plain X keysyms**, grabbed with `XGrabKey` by UISM, mapped by a static table `{keysym, front/rear, EVT_*}` | QEMU `usb-kbd` on EHCI; QMP `input-send-event` key events |
| Jog dials / tune knob | `rotary_encoders` evdev (Xorg ignores it), read by UISM `JogDialListener`: `EV_REL` code **0 = HU tune knob (EVT 103)**, **1 = CCP jog (104)**, **2 = RRC jog (105)**, value = signed detents | `/sbin/g80-jogd` (shim): uinput device `016e:0003`, fed from the USB tablet wheel |
| Touch | `micom_touchscreen` (mtev driver) | QEMU `usb-tablet`, re-emitted by `g80-jogd` as an absolute pointer ("g80emu touch") |
| Volume knob, SWRC Vol ± | handled by the MICOM MCU (volume-step event `0x8310`) | not yet (TODO.md) |

* The keysym table lives in `carpanel.py` (`KEYS`, 79 entries). It was extracted from UISM's static initialisers and named via the `EVT_*` enum in the DWARF of `/usr/lib/debug/app/bin/AppStandBy.debug`. Examples: `k` CCP Home, `j` CCP Back, `l` CCP Menu, `KP_1…KP_9` CCP tilt, `KP_0` CCP push, `F1–F7` SWRC, `BackSpace` HU Back.
* **The `/usr/src/debug` comments are stale:** they say `EVT_KEY_CCP_JOG_DIAL_ENCODER //103`, but this firmware's enum has 103 = HU jog, 104 = CCP, 105 = RRC. Trust the DWARF.
* UISM logs every key to `/log_data/log/log.log` (`KEY P[KP_Right]`, `EventFlow >>>2 ID[104],…,T[MAIN_MENU],C[-1],D[1]`). Use it to check where an event went. `D` is `DISPLAY_T` (1 front, 2 rear, 5 common).
* UISM opens the encoder device **once at startup**, so `g80-jogd` runs from inittab (`J0`), and `g80-jogd-wait` (`Jw`, since 2026-12-22) holds the X session until the device exists (docs/10 §8). `g80-jogd` also **grabs** the tablet, so the wheel never reaches X; otherwise Qt lists scroll on their own as well as with the jog.
* `KP_Add` in UISM toggles "Radio/Media Off" (it looks like the power/volume knob push). It's not in the key table yet.

### 8.3 Emulator changes

* **USB HID moved to EHCI** (`-device usb-tablet,bus=ehci.0`, `usb-kbd,bus=ehci.0`). This guest kernel fails to enumerate full-speed devices on UHCI ("not running at top speed… unable to enumerate"), which is why `/proc/bus/input/devices` was empty before. `usbhid` autoloads fine on EHCI. QEMU's full-speed-only devices (e.g. `usb-serial`) can't attach to EHCI.
* `g80emu run` adds `-qmp tcp:127.0.0.1:4563`. **QEMU 9.0.2 bug:** `input-send-event` with a `device` argument aborts QEMU (`qemu_console_lookup_by_device_name` → `error_abort`). The panel omits `device` and lets QEMU route to the active handler (the polled USB tablet/keyboard).
* HMP `mouse_move` only sends relative motion, which goes to the PS/2 mouse. Use QMP absolute events for the tablet.
* Shim: `/sbin/g80-jogd` + inittab `J0` (in `apply_shim`). Overlay `t1` got both by hand.
* **Kernel 2.6.37 `uinput_write()` injects one event per `write()`** (later kernels loop). `g80-jogd` first batched frames, so only `ABS_X` reached X and touches went nowhere. It now writes event by event.
* **VNC pointer mode:** QEMU picks absolute vs relative per VNC client when it connects. A viewer that connects before the guest has polled the tablet (e.g. right after `g80emu run`) can end up relative, and its motion goes to the unused PS/2 mouse. Reconnect the viewer once the UI is up.

## 9. Region and language (2026-11-11)

* UISM decides the **country variant** and launches every app with it plus a language: `AppHomeMenu … -l:<LANGUAGE_T> -cv:<ECountryVariant>`. Enums from DWARF: `eCVKorea 0, NorthAmerica 1, China 2, General 3, MiddleEast 4, Europa 5, Canada 6, Russia 7, Australia 160`; `LANGUAGE_EN 1, KO 2, …, EN_US 7, FR_NA 21, ES_NA 22`.
* The live source is MICOM **Ask Sys Option (`0204`)**. UISM treats any reply as valid and stores it in `/app/data/uish/uish.db` (SQLite, table `uish_app`, key → 4-byte little-endian int: `CountryVariant`, `SystemVariant1–4`, `DVDRegionVariant`, `DVDLanguageVariant1–2`, `LanguageInfo`). It overwrites the DB at every boot, so editing the DB alone does nothing while the MICOM answers.
* Our old all-zero reply therefore meant **Korea + Korean**, which explains the Korean UI and Settings' language page refusing to change it.
* **Verified:** a reply of `00 01 00 00 00 00 00 00 00` gives `-cv:1 -l:7` and an English North-American UI (SiriusXM instead of DMB). `micom_sim.py --country {kor,usa,chn,gen,mes,eur,can,rus,aus}` sets it (default `usa`). The boot diagnosis log then reads `VariantCode_Status --> Vehicle = 0 Country = 1 …`, though the DB stores the byte under `SystemVariant1`. The byte→field mapping isn't fully understood.
* **System variant (2026-11-16):** bytes 2 to 5 of the `0204` reply are the system variant, most significant byte first. UISM passes it to every app as `-sv:<n>`; apps read it with `AppEngineBase::GetSystemVariant()`. Verified: byte 2 = `02` gives `-sv:33554432`, byte 5 = `02` gives `-sv:2`. The home menu uses bit `0x1` for "navigation fitted" and bit `0x2` for "iBox modem fitted" (`DHAVN_AppHomeScreen_AppData.cpp`); with bit `0x2` the **Bluelink** tile appears on the home screen. `g80emu micom --sysopt 000100000002000000` sets it (the whole reply as hex). The value a real car reports is not known. Byte 2 is also stored as `DVDRegionVariant` in `uish.db`, so the database keys do not follow the byte order.
* **Dead ends:** the kernel param `micom.country=N` is accepted (sysfs shows it) but UISM ignores it. Replying `01` to `0293` changed nothing.

## 6. Why this matters beyond the demo

* **DTS audio fix (goal 1):** MICOM carries the audio-control commands (`0x0110` main channel, `0x0113` volume, `0x0116` mute, `0x0114` setup). With a simulator, audio-routing changes can be tested end to end, including how the stack commands the amp path. Read alongside `/usr/src/debug/DHAVN_GSTAudioRouter/` and `DHAVN_MOSTManager/`.
* **Android Auto (goal 2):** jog-dial integration needs the real key-event command IDs. This work produces them.
* **Telematics (goal 3):** vehicle data (speed, gear, fuel…) also flows through MICOM. The same table defines what can be bridged to MQTT.

---
*Maintained by the G80 Community Software Repair Working Group.*
