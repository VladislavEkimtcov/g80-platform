# Firmware Debloat & Performance Optimization Plan

> Comprehensive architectural audit of background bloatware, runaway indexing daemons, and storage bottlenecks on the 2017 Genesis G80 (DH) 9.2" DIS infotainment platform.

[![Compliance](https://img.shields.io/badge/Legal-DMCA%20%C2%A71201%20Vehicle%20Repair%20Exemption-blue.svg)]()
[![Platform](https://img.shields.io/badge/Architecture-x86%20(IA--32)-blue.svg)]()
[![OS](https://img.shields.io/badge/OS-MeeGo%20IVI%20Linux-green.svg)]()
[![Target](https://img.shields.io/badge/Status-Debloat%20Engineering%20Roadmap-orange.svg)]()

---

## 1. Executive Summary & Problem Definition

Many 2015–2017 Genesis G80 Ultimate owners report progressive sluggishness, delayed touch response, choppy scroll performance on the DIS jog-dial, and extended boot-to-audio times. 

While the vehicle hardware consists of a capable automotive **Intel Atom x86 PC processor with SATA SSD storage**, an exhaustive forensic audit of the stock firmware filesystem (`rootfs.img`, `boot.img`, and `IBOX.tar`) revealed severe software bloat. The system is crippled not by weak hardware, but by:

1. **A runaway desktop semantic file indexer (GNOME Tracker)** configured with **zero throttling** and **debug-level logging** enabled in production builds.
2. **Zombie smartphone synchronization and messaging daemons** inherited from Nokia's mobile handset OS (Nokia N9 / MeeGo Handset).
3. **Automotive testbench network sniffers** left active and listening on TCP ports on consumer vehicles.
4. **Sub-optimal storage configurations**, including mounting the primary writable partition with `data=journal` (double-write penalty on every flash transaction) and dumping raw physical RAM (`/dev/mem`) to disk on every engine start.
5. **Continuous polling by dead 3G telematics services** unable to reach decommissioned cell towers.

Eliminating these non-essential processes and optimizing storage mount flags will free substantial CPU cycles and RAM, restoring near-instantaneous UI fluidity.

> [!NOTE]
> All configuration files, autostart entries, and system daemons cited in this document can be directly inspected in the unpacked root filesystem at [`~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs/`](file://~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs/).

---

## 2. Category 1: The GNOME Tracker Debacle (Primary Cause of System Jank)

The single largest consumer of CPU cycles and flash I/O on the DHAVN platform is **GNOME Tracker** (`tracker-store`, `tracker-miner-fs`, `tracker-extract`, and `DHAVN_TrackerExtractorPlugin`).

```
+-----------------------------------------------------------------------------------+
|                        The GNOME Tracker Execution Loop                           |
+-----------------------------------------------------------------------------------+
| Engine Start / Media Insertion                                                    |
|       │                                                                           |
|       ▼                                                                           |
| /etc/xdg/autostart/tracker-miner-fs.desktop (Throttle=0, CrawlingInterval=-1)     |
|       │                                                                           |
|       ▼                                                                           |
| Full Recursive Filesystem Crawl (/media, /usr_data/media, Optical Disc)           |
|       │                                                                           |
|       ▼                                                                           |
| dhavn-tracker.gschema.override (verbosity='debug')                                |
|       │                                                                           |
|       ▼                                                                           |
| Millions of debug strings flooded to /dev/kmsg & /log_data/log/messages           |
|       │                                                                           |
|       ▼                                                                           |
| /dev/sda7 (/rw_data) mounted with data=journal (Double-write flash penalty)       |
|       │                                                                           |
|       ▼                                                                           |
| RESULT: 100% CPU Saturation, Flash I/O Lockup, Dropped Touch Events & UI Stutter  |
+-----------------------------------------------------------------------------------+
```

### 2.1 Production Firmware Shipped in Debug Verbosity
In `/usr/share/glib-2.0/schemas/dhavn-tracker.gschema.override`:
```ini
# added by honggi.shin
[org.freedesktop.Tracker.Store]
# Possible values: errors, minimal, detailed, debug
# verbosity='minimal'
verbosity='debug'

[org.freedesktop.Tracker.Extract]
# Possible values: errors, minimal, detailed, debug
#verbosity='minimal'
verbosity='debug'

[org.freedesktop.Tracker.Miner.Files]
# Possible values: errors, minimal, detailed, debug
# verbosity='detailed'
verbosity='debug'
```
An OEM engineer (`honggi.shin`) forced all three core Tracker components to **`verbosity='debug'`**. Every song indexed, every album cover examined, and every SQLite statement executed generates verbose debug text written directly to `/log_data/log/messages` on the automotive SSD.

### 2.2 Unthrottled Crawling Configuration
In `/app/share/DHAVN_TrackerExtractorPlugin/TrackerConfig/tracker-miner-fs.cfg`:
```ini
[Indexing]
# Sets the indexing speed (0->20, where 20=slowest speed)
Throttle=0
IndexRemovableMedia=true
IndexOpticalDiscs=true
CrawlingInterval=-1
```
* **`Throttle=0`:** The indexer runs at flat-out 100% CPU without yield intervals.
* **`CrawlingInterval=-1`:** Forces a full recursive re-crawl on system boot if the previous shutdown was not "clean". Because vehicle ignitions cut power abruptly (or enter quick-suspend), the system nearly always flags an unclean shutdown, triggering a heavy crawl every time the engine turns on.
* **`IndexOpticalDiscs=true`:** Keeps the physical CD/DVD disc mechanism active, reading file structures off discs and delaying audio playback.

### 2.3 OEM Band-Aid Evidence
Inside the official update package, LG engineers included `/sbin/tracker_stop`:
```sh
#!/bin/sh
/usr/bin/tracker-control -k
/usr/bin/tracker-control -r
```
The update installer had to forcibly kill Tracker before staging updates because Tracker's runaway database operations routinely locked system resources.

---

## 3. Category 2: Zombie Mobile Phone Daemons (`/etc/xdg/autostart`)

MeeGo IVI was branched from MeeGo Handset Edition (developed by Intel and Nokia for smartphones like the Nokia N9). Multiple background services designed strictly for battery-powered smartphones were never removed from the automotive build:

| Service File | Executable Binary | Nature & Purpose | Impact on Head Unit |
| :--- | :--- | :--- | :--- |
| **`messageserver.desktop`** | `/usr/bin/messageserver` | **Qt Messaging Framework (QMF):** Smartphone SMS, MMS, and email engine linking to `libqmfclient.so.1`, managing `QMailMessageKey` and `QMailAccountId`. | Runs idle 24/7 in background memory; periodically checks non-existent message mailboxes. |
| **`msyncd.desktop`** | `/usr/bin/msyncd` | **Buteo Synchronization Daemon:** Nokia's cloud sync client for contacts, calendars, and tasks over ActiveSync, Google, and Ovi accounts. | Maintains database handles and timers searching for mobile accounts. |
| **`DHAVN_VideoThumbNailer.desktop`** | `/app/bin/DHAVN_VideoThumbNailer` | Custom GStreamer/libav video thumbnail generator. | Spawns background video decoders whenever storage is attached, contending for memory bandwidth. |

---

## 4. Category 3: Factory Testbench Sniffers & Unneeded Tooling

Leftover development and diagnostic software remains installed in the production root filesystem:

### 4.1 K2L ACS Network Sniffer Server (`/app/bin/K2L-init`)
The system contains full testing binaries from **K2L GmbH** (Microchip's MOST development tooling):
* `/app/bin/k2lacsdaemon`: K2L Automotive Communication Standards daemon.
* `/app/bin/ACSTCPConnectorServer`: TCP server listening on **port 5287**.
* `/app/bin/K2L-init`: Startup script assigning IP `172.16.0.100` to the network interface and bridging raw MOST network bus packets to an unauthenticated TCP socket.

### 4.2 Leftover AutoTest Daemons
* `/etc/rc5.d/S98autotest`: Boot script checking for `/app/share/AppEngineeringMode/autotest.conf` and spawning `/app/bin/matagent` (Manufacturing AutoTest Agent).
* `/app/bin/AppMPAutoTest`: Production line automated test suite.
* `/app/bin/DHAVN_autotest`: General diagnostic test runner.

### 4.3 Redundant Desktop Binaries in `/usr/bin/`
* `/usr/bin/htop` (Interactive process viewer left in production).
* `/usr/bin/palimpsest` (GNOME Disks graphical partition editor).
* `/usr/bin/navit` (An entire 388 KB open-source car navigation application left over from upstream reference MeeGo images, completely redundant to Hyundai's proprietary `AppNavi`).
* `/etc/xinetd.d/cvs` & `/etc/xinetd.d/rsync`: Legacy version control and file-sync daemon definitions.
* `/etc/profile.d/nasm.sh`: Environment variables configuring the Netwide Assembler compiler for shell sessions.

---

## 5. Category 4: Dead Services & Phantom "Smart" Apps

### 5.1 Decommissioned 3G BlueLink Telematics Loop
The factory telematics control unit (iBox) contains a hardware 3G baseband modem permanently silenced by the 2022 US 3G carrier sunset.
* The head unit continuously runs `/app/bin/AppIBox` and maintains an active video capture pipeline on `/dev/video/ibox`.
* Inside the iBox Android environment (`IBOX.tar`), services (`com.android.phone.uvo`, `com.hkmc.telematics`, `com.hkmc.downloadservice`, `com.hkmc.HKMC_MADM`) run continuously, attempting to establish carrier cellular registration.

### 5.2 Discontinued Cloud Services
* `/app/bin/AppAhaRadio`: Harman's Aha Radio streaming client; the underlying backend infrastructure was decommissioned years ago.
* `/app/bin/AppPandora`: Legacy automotive Pandora link daemon.

### 5.3 Phantom Desktop Profiles (`/app/share/applications/`)
The application menu contains orphaned `.desktop` launcher definitions for features either abandoned or never implemented:
* `HOME_APP_ID_TWITTER.desktop` (`Exec=21`)
* `HOME_APP_ID_YOU_TUBE.desktop` (`Exec=20`)
* `HOME_APP_ID_STOCK.desktop` (`Exec=10`)
* `HOME_APP_ID_NEWS.desktop` (`Exec=9`)
* `HOME_APP_ID_E_MAIL.desktop` (`Exec=23`)
* `HOME_APP_ID_APP_STORE.desktop` (`Exec=7`)
* `HOME_APP_ID_DLNA.desktop` (`Exec=17`)

---

## 6. Category 5: Storage & Filesystem Architectural Faults

Beyond background processes, the storage and startup configuration introduces severe I/O bottlenecks:

### 6.1 The `data=journal` Write Amplification Penalty
In `/etc/fstab`:
```text
/dev/sda7    /rw_data    ext4    defaults,data=journal,noatime    1 2
```
* **The Mechanism:** `/rw_data` contains `/home`, `/var`, `/tmp`, `/opt`, and all SQLite databases (Tracker, QtServiceFramework). In ext4, `data=journal` forces **both metadata and user data** to be written to the journal before being committed to the main filesystem.
* **The Penalty:** Every write operation is committed twice. On slow automotive NAND flash, this cuts effective write throughput in half and introduces severe latency spikes when SQLite databases flush.

### 6.2 Raw Memory Dump on Every Engine Start
In `/etc/rc.local`:
```sh
if [ ! -d /app/data/bios_fw_updater ]; then
    mkdir /app/data/bios_fw_updater
fi
rm -f /app/data/bios_fw_updater/mem_info
dd if=/dev/mem of=/app/data/bios_fw_updater/mem_info &
```
Every time the car is started, `rc.local` invokes `dd` to copy physical memory (`/dev/mem`) to the SSD in the background to provide a memory snapshot for BIOS updater validation, creating immediate disk contention during boot.

### 6.3 Cold Database Wipe on Every Boot
In `/etc/rc.d/rc.sysinit`:
```sh
rm -rf /home/meego/.config/Nokia/QtServiceFramework_4.8_user.db
```
Forces Qt to completely rebuild its service discovery database from scratch on every cold start, lengthening initialization time.

### 6.4 Active Swap on Flash Memory
In `/etc/fstab` and `/etc/rc.d/rc.sysinit`:
```text
/dev/sda3    swap    swap    defaults    0 0
```
With `swapon -a -e` enabled, when Tracker, Qt daemons, and video thumbnailers consume RAM, the kernel pages out memory to the SSD, locking the UI thread and contributing to flash wear.

---

## 7. Actionable Debloating Plan for the SD Repair Utility

To be packaged into the turnkey community SD Card repair package:

```
+-----------------------------------------------------------------------------------+
|                        Community Debloat Execution Steps                          |
+-----------------------------------------------------------------------------------+
| 1. Autostart Cleanup:                                                             |
|    Disable tracker-store, tracker-miner-fs, DHAVN_TrackerExtractorPlugin,          |
|    messageserver, msyncd, and DHAVN_VideoThumbNailer in /etc/xdg/autostart/       |
|                                                                                   |
| 2. Filesystem Mount Optimization:                                                 |
|    Patch /etc/fstab: Change /rw_data mount flags from 'data=journal' to           |
|    'defaults,noatime,nodiratime,data=ordered,barrier=0'                           |
|                                                                                   |
| 3. Disable Startup Memory Dumping:                                                |
|    Patch /etc/rc.local: Comment out 'dd if=/dev/mem of=...'                       |
|                                                                                   |
| 4. Silence Tracker Logging (Fallback):                                            |
|    If Tracker is kept for USB music indexing: set verbosity='errors' and          |
|    Throttle=15 in tracker-miner-fs.cfg                                            |
|                                                                                   |
| 5. Disable Unused Telemetry & Network Daemons:                                    |
|    Disable K2L ACS testbench servers and Aha Radio / Pandora listeners            |
+-----------------------------------------------------------------------------------+
```

### Verdicts on the plan above (2026-11-15, evidence in §8)

Owner decision: of this plan, only **step 3** is a candidate; everything else is parked. The current shortlist, which adds the syslog fix, is in §10.

| Step | Verdict | Reason |
| :--- | :--- | :--- |
| 1. Disable Tracker (`tracker-store`, `tracker-miner-fs`, `DHAVN_TrackerExtractorPlugin`) | **REJECT** | Idle cost is ~17 MB / <0.5 % CPU; `AppFileManager` and `AppVR` are clients. Cost under a large USB library is unmeasured. |
| 1. Disable `messageserver` | **MOOT** | Already not running. |
| 1. Disable `msyncd` | **PARK** | Safe-looking but saves ~7.5 MB and no CPU. |
| 1. Disable `DHAVN_VideoThumbNailer` | **PARK** | 25 MB RSS idle; effect on the video list untested. |
| 2. `/rw_data` to `data=ordered,barrier=0` | **REJECT** | Removes power-cut protection on the settings partition. `barrier=0` is the dangerous half. |
| 3. Remove the `dd /dev/mem` dump | **KEEP (owner, 2026-12-01: safety trade-off, §9.1)** | ~931 MB written (x2 journaled) per boot, measured. Open items in §9.1. |
| 4. Tracker `verbosity='errors'` | **PARK** | Harmless, needs `glib-compile-schemas`; Tracker is not the log flooder. `Throttle=15` edit is **MOOT** (dead config file). |
| 5. Disable K2L ACS | **REJECT** | Production MOST stack, started by `DHAVN_MOSTManager`. |
| 5. Disable Aha / Pandora | **PARK** | Needs an emulator test that the UISH load sequence survives. |

### Expected Performance Gains

> None of the four gains below has been measured. Treat as hypotheses.

1. **Boot Time:** Significant reduction in boot-to-audio and boot-to-map readiness.
2. **UI Responsiveness:** Elimination of jog-dial menu hitching and touch input latency.
3. **Flash Lifespan:** Substantial reduction in daily NAND write cycles, preventing SSD corruption.
4. **Free Memory:** Immediate recovery of 100+ MB of RAM for smooth Android Auto projection execution.

---

## 8. Verification pass (2026-11-15) — read before acting on §2–§7

Checked against the unpacked rootfs and a live emulator overlay (`t1`, 1 GB RAM, no media attached, no MOST/navi hardware, 9 min uptime). Emulator numbers are indicative, not car measurements.

| Claim above | Finding | Status |
| :--- | :--- | :--- |
| §6.2 `dd /dev/mem` on every boot | Real and large: `mem_info` was **931 MB** (whole RAM), written to `/rw_data` (`data=journal`, so ~2x that in flash writes) per boot. Readers: `AppEngineering` runs `dmidecode -d /app/data/bios_fw_updater/mem_info -s bios-release-date`; `AppUpgrade` and `AppMPAutoTest` also reference the path (use not yet traced). | Confirmed; biggest verified win |
| §4.1 K2L is a "testbench sniffer" | **Wrong.** `DHAVN_MOSTManager` itself runs `/app/bin/K2L-init start` and monitors `k2lacsdaemon` via `/tmp/k2lacsdaemon.{socket,pid,info}`. This is the production MOST stack. Only the `ACSTCPConnectorServer` line (TCP 5287 on `mn0`) is plausibly optional, and `K2L-init` runs it in the foreground. | Do not disable |
| §2.2 `Throttle=0` etc. | The quoted `tracker-miner-fs.cfg` is a 0.8-style file; Tracker here is **0.14.2** (GSettings) and nothing in `/etc`, `/app/bin`, `/usr/bin`, `/sbin` references that file. Effective config is `dhavn-tracker.gschema.override`, which also sets `sched-idle='always'`, `initial-sleep=5`, and scopes indexing to `/usr_data/media` + removable media with a media-extension whitelist. | Likely dead config |
| §2 Tracker = primary cause of jank, floods logs | Idle: `tracker-store` 7.6 MB RSS, `tracker-miner-fs` 9.6 MB, ~0.1–0.3 % CPU. 8 "tracker" lines of 64,974 in `messages`. `verbosity='debug'` is real but the load under a large USB library is **unmeasured**. Clients found by strings: `AppFileManager`, `AppVR`, `DHAVN_TrackerExtractorPlugin`. | Unproven; removing it breaks features |
| §2 diagram: logs hit `data=journal` | Logs go to `/log_data` (sda8, `data=ordered,barrier=0`), not `/rw_data`. logrotate caps them (10 MB x 20, compressed). Volume is real (~11 MB in 9 min) but the writers are the HMI apps on `local0` (`MMus`, `DHAVN_MOSTManager`, `UIStateManagerDaemon`, `AppMediaPlayer`), partly inflated by missing emulator hardware. | Diagram wrong |
| §3 `messageserver` runs 24/7 | Not running. Its autostart entry has `OnlyShowIn=X-MEEGO-HS;` and uxlaunch skips it. | Wrong |
| §3 `msyncd` | Running, 7.5 MB RSS, 0 % CPU. No DHAVN binary references QMF/Buteo. | True, negligible gain |
| §5 Aha / Pandora / iBox | Running as UISH-launched `bg` apps: 37 / 29 / 18 MB RSS (includes shared Qt pages). UISH loads apps in sequence and the sequence stalls when one fails (seen with the GLES2 crash), so removal needs an emulator test. | True, removal untested |
| §6.1 `data=journal` | Live options: `rw,noatime,barrier=1,nodelalloc,data=journal`; root is also `rootflags=data=journal`. Deliberate power-cut hardening for the partition holding all settings. The §7 proposal (`data=ordered,barrier=0`) trades that away. | True, but do not change |
| §6.4 swap | 1 GB swap present, **0 used**; 446 MB RAM in use (no navi). | No evidence of harm |

Unverified either way: "100 % CPU saturation", "100+ MB RAM recovered", boot-time gains.

## 10. Current shortlist (2026-11-15)

Supersedes the "step 3 only" note in §7. Two go-to changes, nothing else:

| Change | Confidence | Must be settled before shipping |
| :--- | :--- | :--- |
| Remove the `dd /dev/mem` boot dump (§6.2, §9.1) | Measured: ~1.9 GB of writes per boot in the emulator. | Trace what `AppUpgrade` does with `mem_info`. If the updater depends on it, truncate the dump instead of removing it. |
| Make HMI logging async: add the `-` prefix to the `local0.*` line in `/etc/syslog.conf` (§9.2) | Inferred, not measured: per-line sync and line volume were observed in the emulator, where missing hardware inflates logging. Gain on the car may be smaller. | Check the Engineering Mode log switch (§9.3) first. If it cuts the volume, it does so with no firmware change. |

Both edits are on the read-only rootfs, so they ship together in one modified image.

## 9. Items the original audit missed (2026-11-15)

Same sources and caveats as §8. None of these is approved for action; they are recorded for the next reviewer.

### 9.1 More on the memory dump (supports step 3)
- Measured I/O at 14 min uptime (`/proc/diskstats`): sda7 (`/rw_data`) had **3,880,956 sectors written (~1.9 GB)** against 38 MB for sda8 (logs). The dump is essentially all of it, and the 2x journaling cost is real.
- The `dd` took ~5 minutes in the emulator (file mtime 16:23, boot 16:18), running in the background while UISH loads every app. Car timing unknown, but any trip shorter than the dump cuts power mid-write on the journaled settings partition.
- Open before shipping: (a) what `AppUpgrade` and `AppMPAutoTest` do with `mem_info`; (b) whether a 1 MB truncated dump (`bs=1M count=1`) still satisfies `dmidecode -d`, which depends on where this BIOS places the SMBIOS table; (c) fallback is to accept a blank BIOS date in Engineering Mode.
- Traced 2026-12-01 (`strings` over the whole firmware): the only files naming `bios_fw_updater` are `rc.local`,
  `/sbin/bios_fw_updater`, `AppEngineering`, `AppMPAutoTest` and `AppUpgrade` (which only launches the updater).
  The three readers all run `dmidecode -s bios-release-date` first and
  `dmidecode -d /app/data/bios_fw_updater/mem_info -s bios-release-date` after it (by string order a fallback;
  not disassembled). So the dump exists for the BIOS release date, and the BIOS updater of a factory update
  is a reader. The only SMBIOS location on record is the emulator's SeaBIOS (`0x000F52C0`); the car's is unknown.
- Emulator effect seen 2026-12-01: with a busy host the dump ran >9 min after boot (load 13-17, ~20 MB free
  RAM); the UISH load sequence took ~3.5 min and screen changes (HOME) lagged until it finished.
- **Decision (owner, 2026-12-01): keep the dump, on the car and in the emulator, as a safety trade-off.**
  The BIOS updater depends on it and a failed BIOS-date read during a factory update is not a risk worth the
  speed. Do not propose removing or truncating it again without new evidence about the updater.

### 9.2 Synchronous syslog for all HMI app logging
`/etc/syslog.conf`: `messages` is written async (`-/log_data/log/messages`) but the HMI channel is not: `local0.*  /log_data/log/log.log` has no `-` prefix, so sysklogd syncs after every line. 39,364 lines in 9 min on that channel; `jbd2/sda8-8` was visible in `top`. One-character fix, cost is losing the last few log lines on power cut. Lives on the read-only rootfs.

### 9.3 Log volume has a supported off switch
`AppEngineering` has an Engineering Mode > Log Setting screen with "Enable Log / Disable Log" and a per-application "Log Level Setting", backed by `libDHAVN_LogEnabler` / `libDHAVN_LogUtil`, and it swaps `/etc/logconf/syslog.conf.origin` and `.capture`. This may cut logging with no firmware modification. What each setting actually does is not yet traced.

### 9.4 Unlimited core dumps onto the journaled partition
`kernel.core_pattern = /app/data/debug/core`, `core_uses_pid = 1`, and the HMI apps run with core size **unlimited** (`/proc/<AppMediaPlayer>/limits`). Each app crash writes a full core to `/rw_data`: the emulator had five cores of ~82 MB each from one boot. `rc.sysinit` wipes `/app/data/debug/*` at next boot, so they never accumulate, but a crash-looping app on a car costs ~160 MB of flash writes per crash. Zero cost on a healthy unit; the emulator crashes are emulator artifacts.

### 9.5 Every app is preloaded at boot
UISH starts all apps as `bg` processes during boot. Largest idle RSS: `AppUserManual` 94 MB, `AppVR` 67 MB, `AppMediaPlayer` 67 MB, `AppXMData` 42 MB, `AppXMAudio` 42 MB (RSS includes shared Qt pages). This, not the daemons in §3, is where boot time and RAM go. Launch config appears to be `/app/data/uish/dhavn_uistate_mgr_daemon.xml` + `uish.db` (not yet read). Lazy-loading is high risk for the same reason as removing Aha/Pandora.

### 9.6 Checked and found fine
- `e2fsck -y` runs on sda7, sda8, sda10 on every boot before mounting, serially. Non-forced, so normally just a journal replay; forced (`-f`) only after a CPU watchdog reset.
- `/etc/readahead.packed` exists, so the `sleep 10` branch in `rc.sysinit` and the `sreadahead-pack` rebuild never run.
- I/O scheduler `deadline`, `swappiness=30`, `dirty_writeback_centisecs=1500`: reasonable.
- `sshd` listens on `0.0.0.0:22` (`S55sshd`). Not a performance item; noted for the security docs.

---
*Maintained by the G80 Community Software Repair Working Group.*
