# Engineering & Service Menu Reference Manual

> Technical reference manual, service procedures, access codes, and configuration parameters for the on-board Engineering and Dealer menus (`AppEngineering`) on the 2017 Genesis G80 (DH) 9.2" DIS infotainment platform.

[![Platform](https://img.shields.io/badge/Architecture-Intel%20Atom%20x86%20(IA--32)-blue.svg)]()
[![OS](https://img.shields.io/badge/OS-MeeGo%20IVI%20Linux-green.svg)]()
[![Subsystem](https://img.shields.io/badge/Binary-AppEngineering%20(AppID%2039)-orange.svg)]()
[![Access](https://img.shields.io/badge/Classification-OEM%20Service%20Manual-green.svg)]()

---

## 1. Overview & Architecture

The 2017 Genesis G80 DIS 9.2" head unit integrates a dedicated engineering and workshop diagnostic application (`/app/bin/AppEngineering`, App ID `39`). The interface provides factory technicians, validation engineers, and service personnel with low-level diagnostics, hardware variant coding, telecommunications configuration, and system maintenance utilities.

The application interfaces directly with:
1. **Operating System Utilities:** Serial console management (`/etc/inittab_console_ctl`), USB network interface configuration (`/sbin/ifconfig usb0`), USB HID desktop pointer/keyboard drivers, and screenshot capture tools.
2. **Persistent Vehicle Configuration:** Non-volatile configuration databases (`/rw_data/data/AppEngineeringMode/SystemConfig.db`) and Micom variant registers governing vehicle models, regional tuning, optical drive region locks, and hardware options.
3. **Vehicle Network Interfaces:** OBD-II / UDS diagnostic request/clear engines and 150 Mbps MOST optical ring bus continuity tests.
4. **Subsystem Coprocessors:** Direct hardware reset lines and status channels for satellite radio, broadcast tuners, dead-reckoning GPS, Bluetooth transceivers, and optical disc mechanisms.

```
+───────────────────────────────────────────────────────────────────────────────────+
|                           Engineering Menu Architecture                           |
+───────────────────────────────────────────────────────────────────────────────────+
|                                                                                   |
|   1. Touchscreen Entry Gesture:             2. Command-Line Entry:                |
|      Settings -> General -> Hold Jog Cue       /app/bin/AppEngineering [-mapcare] |
|              │                                                  │                 |
|              ▼                                                  ▼                 |
|   SettingsAppEngine                             QDeclarativeEngine (Qt Quick 1.0) |
|   EVT_SOFT_DYNAMICS_MAP_CARE (1023)                             │                 |
|              │                                                  │                 |
|              ▼                                                  │                 |
|   UIStateManagerDaemon (App ID 1)                               │                 |
|              │                                                  │                 |
|              ▼                                                  ▼                 |
|   AppEngineering (App ID 39) ─────► Authentication Gate (AppEngineer_PinCodeKeypad)
|                                                         │                         |
|                       ┌─────────────────────────────────┴────────────────────┐    |
|                       ▼                                                      ▼    |
|               Category PIN Codes (e.g. 1358, 4763)                   Master PIN: 0428     |
|                       │                                                      │    |
|                       ▼                                                      ▼    |
|           Isolated Submenu Display                              Full Engineering Mode     |
|           (Software, Hardware, etc.)                            (All Submenus Active)     |
+───────────────────────────────────────────────────────────────────────────────────+
```

---

## 2. Access Procedures

The service menu can be invoked via the in-vehicle touchscreen interface, serial/SSH terminal sessions, or inter-process communication signals.

### 2.1 Method 1: In-Vehicle Touchscreen Gesture

The primary access procedure from the vehicle cabin requires no external tooling:

1. Turn the ignition switch to **ACC** or **ON**.
2. From the Home screen, navigate to **Settings** $\rightarrow$ **General**.
   *(Note: On firmware builds released prior to March 2021, the menu path is **Settings** $\rightarrow$ **System**).*
3. Locate the **Visual Cue** icon situated in the center vertical divider between the left and right menu panes (`menu_visual_cue_bg.png` at coordinates `x=566, y=198`). This icon displays the 4-way DIS jog-dial arrow cues.
4. **Press and hold** the center of the Visual Cue icon for **3 seconds**.
5. The head unit sounds an audible confirmation tone (`ManualBeep`) and loads the **Dealer Mode** main screen (`MapCare_MainEx.qml` or `MapCare_Main.qml`).

### 2.2 Method 2: Command-Line Execution

When operating within an emulated test environment, maintenance root shell, or diagnostic terminal:

```bash
# Launch Simple Engineering Mode (standard diagnostic screen)
/app/bin/AppEngineering

# Launch Dealer Mode (technician layout)
/app/bin/AppEngineering -mapcare
```

### 2.3 Method 3: Touchscreen Diagnostic Overlay Hotspot

When Simple Engineering Mode (`AppEngineer_Main.qml`) is active, a designated diagnostic touch area is located at coordinates:
- **Location:** `x = 1260`, `y = 700` (`20x20` pixel region in the lower-right corner of the 1280x720 panel).
- **Operation:** Pressing and holding this area toggles an on-screen diagnostic overlay displaying active hardware country code, system variant indices, and DVD region data.

### 2.4 Method 4: Inter-Process Communication (IPC / D-Bus)

The application registers D-Bus service `com.lge.car.eng.service` (object paths `/ver`, `/bt`, `/deck`, and `/navi`) and responds to App ID `39` (`HOME_APP_ID_ENGINEERING.desktop`). System event `EVT_SOFT_DYNAMICS_MAP_CARE` (code `1023`) sent to `UIStateManagerDaemon` triggers foreground transition.

---

## 3. Security Authentication & PIN Access Codes

All category submenus in both Dealer Mode and Simple Engineering Mode are gated by a 4-digit PIN authentication screen (`AppEngineer_PinCodeKeypad.qml`).

The factory PIN codes for each operational domain are:

| Domain / Submenu | PIN Code | Operational Scope |
| :--- | :---: | :--- |
| **Master Engineering Unlock** | **`0428`** | **Full Engineering Mode:** Unlocks all system categories simultaneously (`flagState = 9`) without requiring additional PIN entry. |
| **Software** | `1358` | Displays version tree for OS, kernel, BIOS, Micom, FPGA, INIC, Gracenote, and MapCare. |
| **Hardware** | `4763` | CD/DVD optical deck health telemetry, lifetime hours, temperatures, and antenna connections. |
| **Dynamics** | `0716` | Diagnostic interfaces for Radio, SiriusXM, HD Radio, DSP Audio equalization, and Navigation. |
| **Variant** | `6172` | Vehicle model coding (DH, DH PE, KH, VI), regional country codes, DVD regions, and equipment flags. |
| **Diagnosis** | `5173` | OBD-II / UDS diagnostic trouble code read/clear, MOST Ring Break Diagnosis, and module resets. |
| **Log Setting** | `4259` | System-wide logging toggle, per-daemon verbosity controls, and USB log export. |
| **AutoTest / ETC** | `4260` | Interactive serial console activation (`ttyPCH2`), IP configuration, mouse/keyboard input controls. |
| **S/W Update** | `4590` | Software update staging and execution from USB or internal storage. |
| **MapCare Mode** | `3649` | Direct foreground execution of the Navigation MapCare update routine. |

---

## 4. Operating Tiers

The engineering suite implements three hierarchical operating modes:

```
+─────────────────────────────────────────────────────────────────────────────────────────────+
|                                    System Operating Tiers                                   |
+─────────────────────────────────────────────────────────────────────────────────────────────+
|  1. Dealer Mode (MapCare_MainEx.qml / MapCare_Main.qml):                                    |
|     - Title: "Dealer Mode"                                                                  |
|     - Interface intended for routine dealership maintenance, diagnostics, and map servicing.|
|     - Categories: Software, Hardware, Dynamic, Variant, Diagnostic, Log System.             |
|                                                                                             |
|  2. Simple Engineering Mode (AppEngineer_Main.qml):                                         |
|     - Title: "Engineering Mode"                                                             |
|     - Default entry mode when AppEngineering is executed directly without switches.         |
|     - Individual submenus require their respective 4-digit PIN.                             |
|                                                                                             |
|  3. Full Engineering Mode (AppEngineer_FullMain.qml):                                       |
|     - Title: "Full Engineering Mode"                                                        |
|     - Activated by entering Master PIN 0428.                                                |
|     - Direct, persistent access to Diagnostic, Variant, System Config, Hardware, Software,  |
|       Dynamics, S/W Update, and Simple Mode toggle.                                         |
+─────────────────────────────────────────────────────────────────────────────────────────────+
```

---

## 5. Functional Specifications & Menu Controls

### 5.1 Service & Developer Utilities (`AutoTest` / ETC Menu)

Access: PIN `4260` (or directly via Full Engineering Mode).

#### 1. Interactive Serial Console (`ttyPCH2`)
- **Control:** "Console On/Off" toggle.
- **System Action:** Executes `/etc/inittab_console_ctl on`. Copies `/etc/console_on` to `/etc/inittab`.
- **Interface:** Activates an interactive root login shell (`agetty`) on the physical UART serial interface at **115200 baud, 8N1** (`ttyPCH2`).

#### 2. Network Interface Configuration (`IpConfigMain.qml`)
- **Control:** Static IP address, subnet mask, and gateway configuration keypad.
- **System Action:** Generates `/home/meego/myip.sh` and executes:
  ```bash
  modprobe smsc95xx
  /sbin/ifconfig usb0 <IP_ADDRESS> netmask <NETMASK>
  /sbin/route add default gw <GATEWAY>
  ```
- **Interface:** Enables high-speed TCP/IP networking through standard SMSC LAN9500 / LAN95xx USB-to-Ethernet adapters connected to the console USB port. Default host IP: `172.16.0.100/24`.

#### 3. USB HID Desktop Pointer & Keyboard Support
- **Mouse Pointer:** `UIListener.mouseCursorEnDisable(true)` enables standard USB mouse tracking and renders a desktop cursor pointer on the display panel.
- **Keyboard Input:** `UIListener.keyboardEnDisable(true)` routes alphanumeric keystrokes from standard USB keyboards to text inputs.

#### 4. Thermal & Hardware Watchdog Controls
- **Cooling Fan Manual Control:** `SystemControl.fanControl()` selects between `OFF (0)`, `LOW / ROW ON (1)`, and `HIGH ON (2)`.
- **Watchdog Reset Telemetry:** Displays cumulative hardware reset event counters:
  - `SSD WDT Count`
  - `BIOS WDT Count`
  - `CPU WDT Count`
- **Watchdog Clear:** `SystemControl.RequestWDTClearToMicom()` resets all counters in Micom non-volatile memory.

#### 5. Additional Hardware Validation (Page 2)
- **USB Eye Pattern Test:** Writes test mode command `1` to `/sys/bus/usb/devices/usb1/eye_pattern_test` to verify USB 2.0 PHY compliance.
- **Touch Screen Test (`Engineer_TouchTest.qml`):** Grid alignment and multi-touch response verification.
- **Hard Key Verification (`Engineer_RandomKeyTest.qml`):** Verification utility for steering wheel controls and DIS jog-dial switches.

---

### 5.2 Vehicle Variant & Equipment Coding (`Variant/`)

Access: PIN `6172`. Writes parameters to non-volatile database tables and Micom registers via `VariantSetting.SaveVariant_Data()`.

#### 1. Vehicle Project Model (`Engineer_Variant_Vehicle.qml`)

| Index | Value | Model Code | Application |
| :---: | :---: | :--- | :--- |
| `0` | `0` | **DH** | Hyundai Genesis Sedan (2015–2016) |
| `1` | `1` | **KH** | Kia K900 |
| `2` | `2` | **VI** | Hyundai Equus |
| `3` | `4` | **DH PE** | Genesis G80 Facelift / Product Enhancement (2017+) |

*Note: Selecting `DH PE` enables specific initialization scripts in `/etc/rc.d/rc.sysinit` required for modern smartphone projection interfaces and INIC MOST controllers.*

#### 2. Country / Regional Destination (`Engineer_Variant_Country.qml`)
Configures broadcast frequency bands, channel raster steps, language sets, and regulatory defaults:
- `00`: Korea (KOR)
- `01`: United States (USA)
- `02`: China (CHN)
- `03`: General Export (GEN)
- `04`: Middle East (MES)
- `05`: Europe (EUR)
- `06`: Canada (CAN)
- `07`: Russia (RUS)
- `0xA0`: Australia (AUS)

#### 3. Optical Drive Region Lock (`Engineer_Variant_DVDRegion.qml`)
Configures DVD playback region code between `0x00` (Region Free) through `0x06`.

#### 4. Hardware Equipment Options Matrix (`Engineer_VariantSystemDelegate.qml`)

| Parameter | Configuration Property | Function Description |
| :--- | :--- | :--- |
| **Navigation** | `variant.navigation` | Enables or disables GPS navigation software and map views. |
| **iBox** | `variant.ibox` | Telematics control unit interface over MOST optical bus. |
| **MOST AMP** | `variant.MOST` | Directs primary audio output to external optical amplifier. |
| **Rear Monitor** | `variant.RearMonitor` | Dual Rear Seat Entertainment (RSE) monitor output. |
| **Radio Region**| `variant.RadioRegion` | AM/FM tuner frequency band and step configuration. |
| **RHD** | `variant.RHD` | Right-Hand Drive display layout and jog orientation. |
| **Limo** | `variant.Limo` | Limousine / extended wheelbase rear climate integration. |
| **Lexicon** | `variant.Lexicon` | Discrete Logic 7 17-speaker surround DSP processing. |
| **Parking Assist**| `variant.ParkingAssist`| Rear camera parking guidance lines and ultrasonic overlay. |
| **Advanced Cluster**| `variant.AdvancedCluster`| Navigation prompts routed to instrument cluster LCD. |
| **HUD** | `variant.hud` | Navigation and safety data output to Head-Up Display. |
| **Rear USB / iPod**| `variant.RearUSB` | Rear center console USB and iPod connectivity. |
| **CDC** | `variant.CDC` | External multi-disc CD changer integration. |
| **RRC** | `variant.RRC` | Rear center armrest jog-dial and switch control panel. |
| **Rear MIC** | `variant.rearMIC` | Rear cabin voice recognition and telematics microphone. |

---

### 5.3 Diagnostic Logging Management (`LogSetting/`)

Access: PIN `4259`.

#### 1. System Logging Master Control
- **"Disable Log":** Executes `LogSettingData.DisableAllLog()`. Replaces `/etc/logconfig/loggerinfo.xml` with `/app/data/AppEngineeringMode/shell/DisableAllLog.xml`. Halts continuous disk write activity to `/log_data/log/log.log`, significantly decreasing storage I/O load.
- **"Enable Log":** Restores standard verbose logging via `/app/data/AppEngineeringMode/shell/defaultLog.xml`.

#### 2. Per-Process Logging Verbosity
Configures individual logging levels across 11 discrete stages (`ASSERT`, `LOW`, `TRACE`, `MEDIUM`, `INFO`, `HIGH`, `SIGNAL`, `SLOT`, `TRANSITION`, `CRITICAL`, `Disable`) for all active daemons, including:
- `QCANController`, `AppEngineering`, `Radio`, `AppBtPhone`, `AppInfo`, `AppMediaPlayer`, `DHAVN_MOSTManager`, `UIStateManagerDaemon`, etc.

#### 3. Log Export & Maintenance
- **Save System Log to USB:** Exports `/log_data/log/` archives to an attached FAT32 USB drive.
- **Navi Log Copy to USB:** Dumps navigation route calculation and GPS track logs.
- **AF Log Copy to USB:** Dumps App Framework lifecycle and event traces.
- **Clear Log:** Purges cached log files (`UpgradeVerInfo.clearLogFile()`).

---

### 5.4 Vehicle Diagnostics & Module Control (`Diagnosis/`)

Access: PIN `5173`.

#### 1. OBD-II / UDS Diagnostic Trouble Codes (DTCs)
- **Read Active DTCs:** Queries current active DTCs (`DiagnosticReq.ReadActiveDTC()`).
- **Read All DTCs:** Queries historical and pending fault codes (`UIListener.startDTCReq()`).
- **Clear DTCs:** Broadcasts UDS service `0x14` (ClearDiagnosticInformation) to clear fault codes (`DiagnosticReq.ClearActiveDTC()`).

#### 2. MOST Ring Break Diagnosis (RBD) (`Engineer_Diagnosis_MostRBD.qml`)
- Executes automated optical continuity loopback tests across the 150 Mbps MOST optical ring.
- Displays an interactive schematic identifying link status between:
  ```text
  [ Head Unit (HU) ] ───► [ External Amplifier (AMP) ] ───► [ Telematics (iBox) ] ───► [ HU ]
  ```
- If continuity is broken, the specific open fiber segment is highlighted.

#### 3. Module Reset Commands (`Engineer_Diagnosis_ModuleReset.qml`)
Allows sending targeted hardware reset signals to individual subsystem coprocessors:
- **SiriusXM Module:** Resets satellite radio ASIC (`EngineerData.App_XM`).
- **DMB Module:** Resets digital broadcast tuner (`EngineerData.App_DMB`).
- **GPS Module:** Issues cold restart to GPS receiver (`EngineerData.App_Navi`).
- **Bluetooth Module:** Resets CSR Bluetooth transceiver (`EngineerData.App_Bluetooth`).
- **Deck Module:** Resets optical disc drive controller (`EngineerData.App_Deck`).

#### 4. System Maintenance Commands (`Engineer_Diagnosis_Command.qml`)
- **System Reset:** Restarts the main Intel Atom Linux processor (`SystemControl.resetSystem()`).
- **Factory Reset / Delivery Mode:** Restores factory delivery defaults.
- **Delete Navi Data:** Erases stored routes, address books, and user POI caches.
- **Eject All Discs:** Executes optical changer mechanism emergency eject cycle.

---

### 5.5 Hardware Telemetry & Deck Specifications (`Hardware/`)

Access: PIN `4763`.

#### 1. CD/DVD Optical Mechanism Telemetry (`Engineer_Hard_Deck.qml`)
Displays drive status and operational telemetry:
- Firmware version
- Cumulative laser lifetime running hours
- Internal temperature sensor readout (°C)
- Tray eject and disc insert sensor states
- Spindle modes (Random, Repeat, Scan)
- Mechanism error codes and loading failure flags

*Note regarding DTS-CD audio output:* The internal C++ library function `DeckEngineerMode::SetInitSetting2a` (used to configure `nDTSOutput=1` for raw bitstream S/PDIF output) is not linked to any graphical interface button. Applying S/PDIF initialization requires direct script/D-Bus invocation or application-level patching.

#### 2. Connectivity & Harness Status (`Engineer_Hard_Connect.qml`)
Displays real-time hardware line status for:
- **Antennas:** AM/FM Radio, DMB, GPS Phantom Power, Cellular Telematics, SiriusXM Satellite.
- **Port Interfaces:** Front Console USB (`USB_F`), Front iPod (`iPod_F`), Rear Console USB (`USB_R`), Rear iPod (`iPod_R`), 3.5mm Analog AUX Jack.
- **Control Units & Panels:** Central Control Panel (CCP jog-dial), Rear Seat Remote Control (RRC), Front 9.2" LCD, Dual Rear Monitors.

---

### 5.6 Subsystem Tuning Interfaces (`Dynamic/`)

Access: PIN `0716`. Links directly to dedicated subsystem validation panels:

- **AM/FM Radio:** Signal strength (RSSI), signal-to-noise ratio (SNR), multipath distortion indices, and stereo separation thresholds.
- **HD Radio:** Digital lock status, bit error rate (BER), audio packet sync, and multicast channel status.
- **SiriusXM Satellite Radio:** Terrestrial repeater vs. satellite signal strength, antenna status, carrier lock, and diagnostic tables.
- **Audio DSP Equalization (`Engineer_Dynamic_Sound.qml`):** Direct adjustment of Loudness (LD), 3-band parametric EQ (Bass, Mid, Treble), Fader/Balance offsets, QuantumLogic Surround settings, and Speed-Dependent Volume Control (SDVC) sensitivity curves.

---

### 5.7 System Inventory & Version Readout (`Software/`)

Access: PIN `1358`. Compiles full hardware and software version tree:

```text
├── System Software Version
├── Linux Kernel Version (2.6.35-7.65)
├── BIOS Release Date & Version
├── MICOM Firmware Version (Power/CAN Controller)
├── Optical Disc Drive (DECK) Firmware
├── Voice Recognition (VR) & Text-To-Speech (TTS) Engine Versions
├── Cellular Telematics Modem & iBox Firmware
├── Tuner Modules: SiriusXM, HD Radio, DAB, DMB
├── GPS Firmware & Map Database Release
├── FPGA Logic Version & Hardware Driver Revision
├── SSD Storage: Manufacturer Model, Firmware Revision, and Serial Number
└── MOST INIC: Optical Bus Controller Version, MAC Address, Node Address, and Mode
```

---

## 6. Operational Reference Summary

| Service Operation | Required Menu Path | Access PIN | Resulting System Action |
| :--- | :--- | :---: | :--- |
| **Open All Engineering Menus** | Simple Mode -> Any Category | **`0428`** | Sets `flagState = 9`, promoting session to Full Engineering Mode. |
| **Enable Serial Console** | `ETC` -> `Console On/Off` | `4260` | Spawns interactive root shell on hardware UART `ttyPCH2` (115200 baud). |
| **Configure USB Ethernet** | `ETC` -> `IP Config` | `4260` | Loads `smsc95xx` driver and configures static IP on `usb0`. |
| **Enable Desktop Mouse/Keys** | `ETC` -> `Cursor/Keyboard Enable` | `4260` | Activates standard USB HID mouse pointer and keyboard drivers. |
| **Disable Flash Storage Logging**| `Log Setting` -> `Disable Log` | `4259` | Halts synchronous logging to `/log_data/log/log.log`, reducing SSD wear. |
| **Set Facelift Model (DH PE)** | `Variant` -> `Vehicle` -> `DH PE` | `6172` | Sets Project Code `4`, enabling modern smartphone projection support. |
| **Set DVD Region Code** | `Variant` -> `DVD Region` | `6172` | Configures optical drive region lock (`0x00` Region Free through `0x06`). |
| **Test Optical Bus Continuity** | `Diagnosis` -> `MOST RBD` | `5173` | Runs Ring Break Diagnosis loopback test across the MOST fiber loop. |
| **Query / Clear Vehicle DTCs** | `Diagnosis` -> `DTC` | `5173` | Reads and clears active/stored diagnostic trouble codes. |

---

## 7. Document Cross-References

- [01. Architecture Overview](file://~/g80_retromod/docs/01_architecture_overview.md) — Hardware architecture of the Intel Atom x86 PC and MOST bus.
- [06. Diagnostic Access & Tooling](file://~/g80_retromod/docs/06_access_and_tooling.md) — Maintenance SD payloads, console ports, and static IP configuration.
- [09. Firmware Debloat & Performance](file://~/g80_retromod/docs/09_firmware_debloat_and_performance.md) — Analysis of storage write reduction and logging controls.
- [10. Firmware Emulation Guide](file://~/g80_retromod/docs/10_firmware_emulation_guide.md) — Running `AppEngineering` within the QEMU emulator.
- [12. DTS-CD Investigation Log](file://~/g80_retromod/docs/12_dts_investigation_log.md) — S/PDIF optical routing and deck initialization parameters.
- [13. CarPlay Investigation Log](file://~/g80_retromod/docs/13_carplay_investigation_log.md) — Vehicle model detection (`DH PE`) and gadget role switching.
- [16. Telematics Subsystem Specification & Architecture](file://~/g80_retromod/docs/16_bluelink_telematics_investigation.md) — Telematics gateway architecture and MM-CAN bus interfaces.
- [20. iBox Telematics Engineering Mode & Diagnostic Reference Manual](file://~/g80_retromod/docs/20_ibox_engineering_reference_manual.md) — iBox E400 telematics unit engineering menu, hidden door protocols, and ADB controls.
