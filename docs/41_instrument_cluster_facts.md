# 41. Instrument Cluster Content Path — Statement of Fact (2026-12-05)

This document records, as established fact, how the factory head unit drives the
LCD instrument cluster's *content* — media state, media text, station and phone
information — on the 2017 G80 (9.2" DIS,
`DH17MY.USA.SOP.210318.001`). Turn-by-turn guidance to the cluster is already
covered by `docs/39_hud_turn_guidance_facts.md` and is not repeated here. This
document deliberately contains only what the system *does*; for open questions
and the work needed to close them, see
`docs/42_instrument_cluster_excursion.md`.

Firmware paths below use `$R` = the unpacked DIS rootfs and `navi_apps/Bin/`
(see `docs/36_park_and_passenger_seat_detection.md` for the full paths). Where
a claim rests on binary inspection or a live car log rather than shipped
source, it is tagged **[strings]**, **[disasm]** or **[car]** in the manner of
doc 36.

---

## 1. The cluster is an MM-CAN node the HU drives directly

The cluster is CAN node **B2955** on **MM-CAN** (1 Mbps), distinct from the HUD
(B2956) and the clock (B2957) — `UIStateManagerDaemon` DTC strings, cited in
`docs/36_park_and_passenger_seat_detection.md:99`. The DIS's `can0` is created
by the `micomspi` SPI kernel driver bridging to the MICOM MCU
(`excursion2/card/x2_20261116_133457/roleswitch/dmesg_after.txt:755`; brought
up at 1 Mbps in `etc/rc.d/rc.local:10-11`).

The iBox is **not** a dependency of this path. It is another MM-CAN node with
its own parallel cluster API (§5). The MOST ring is not involved, and the
cluster is **not** a SWDL target: the HU's MOST flash path addresses only the
iBox (FBlock `0x501`) and AMP (`0x502`) (`findings.md:284-291`, F9).

## 2. Media state — binary frame `0x114`, fully decoded in shipped source

`DHAVN_AppMediaPlayer`, `DHAVN_AppPandora`, `AhaRadio` and `AppDAB` send an
8-byte media-state frame, CAN ID `0x114`, through `DHAVN_QCANController` onto
`can0`. The layout is a 64-bit big-endian bitfield
(`CExternalNotifier::SendClusterData`, `$R/.../DHAVN_AppPandora_Notifier.cpp:57-70`,
`$R/.../DHAVN_AppMediaPlayer_Notifier.cpp:1053-1120`):

| Bits (MSB→LSB) | Field |
| :--- | :--- |
| 1 | `HU NAVI ONOFF` |
| 7 | `HU_OpState` |
| 3 | `HU_Tuner_Area` |
| 5 | `HU_Preset_Number` |
| 16 | `HU_Track_Number` |
| 6 | `HU_Play_time_Sec` |
| 7 | `HU_Play_time_Min` |
| 6 | `HU_Play_time_Hour` |
| 9 | `HU_Frequency` |
| 4 | `HU_Disc_select_No` |

`HU_OpState` values per source
(`clusterStates[][]`, `$R/.../DHAVN_AppMediaPlayer_Notifier.cpp:77-109`):
JUKEBOX `0x07`, USB `0x65`, CD `0x52`, CD-DA `0x51`, DVD-A `0x53`, IPOD
`0x61`, AUX `0x6B`, BLUETOOTH `0x08`. `OpState` of `0x00`/`0xFF` is refused as
invalid. Before "CAN DB v0.12.01" this frame used ID `0x1E3` (history comment
at `$R/.../DHAVN_AppMediaPlayer_Notifier.cpp:1050-1052`).

Facts worth knowing before synthesizing anything:

* The frame is only sent while cluster update is enabled and no call is in
  progress (`IsClusterUpdate() && !IsCalling()`).
* `AppBtPhone` sends it, too, from a table of call states: `0x74`, `0x72`, and `0x73` when the call is over
  **[disasm]**; on the car `0x71` to `0x74` came as `7x FF FF FF FF FF FF FF`, and the radio's own state
  0.1 s after `0x73` **[car, 2026-12-23]**. Never write over `0x71`, `0x72` or `0x74`.
* It is sent on a change only (with a song's time: once a second). Who starts later has not heard it.
* Event 6025 `EVT_UPDATE_CLUSTER` from UISM (command 5, display 5) makes `AppRadio`, `AppXMAudio` or
  `AppMediaPlayer` send its state and text again **[source, disasm]**.
* Pandora's progress variant sends **placeholder values** for every field it
  does not have (tuner area `0x7`, preset `0x1F`, track `0xFFFF`, frequency
  `0x1FF`, disc `0xF`; only OpState and play time are real,
  `$R/.../DHAVN_AppPandora_Notifier.cpp:74-113`). "All ones" in a capture is
  normal, not corruption.
* DAB packs the same idea differently: `(opState & 0x7F) |
  (presetNumber & 0x1F) << 8 | 0xFFFFFFFFFFFFE080`
  (`$R/.../AppDAB/src/DABAppEngine.cpp:1895-1905`).

## 3. iBox DLNA state — binary frame `0x1E3` (`HU_CLU_PE_09`), fully decoded

`DHAVN_AppIBox` (not a `0x114` sender) sends its own 8-byte frame, CAN ID
`0x1E3`, on DLNA track-position updates. Field table
`{startByte, startBit, bitSize}` from
`$R/.../DHAVN_AppIBox/src/DHAVN_AppIBox_CANMessage_HU_CLU_PE_09.cpp:3-20`:

| Field | Byte.Bit | Size | Values |
| :--- | :--- | :--- | :--- |
| `OP_STS` | 0.0 | 8 | `0x00` initial, `0xB2` DLNA, `0xFF` invalid |
| `PRESET_NO` | 1.3 | 5 | |
| `FREQ_CH_NO` | 2.0 | 11 | |
| `HD_NO` | 3.4 | 4 | |
| `DISC_NO` | 3.1 | 3 | |
| `PLAY_TIME_HOUR` | 4.2 | 7 | |
| `PLAY_TIME_MIN` | 5.4 | 6 | |
| `PLAY_TIME_SEC` | 6.6 | 6 | |
| `TRACK_NO` | 7.0 | 14 | |

Set from `MOSTMessageHandler::onTimePosition`
(`$R/.../DHAVN_AppIBox_MOSTMessageHandler.cpp:102-123`) and emitted through
`CANMessageSender` → `CQCANController_ApplnTxRx` → `Can_data_send(SQCanFrame)`.

## 4. Text — the CAN-TP micom D-Bus route, framing fully known

All cluster-bound *text* (track/artist, station names, phone number and
contact name, and navigation's `0xF0`/`0xF4` from doc 39) travels as CAN-TP
messages via session D-Bus: `LgeDBus_CANTPSendMsg(ay)` on `com.lge.car.micom`
object `/Dtc`, forwarded by the micom manager to MICOM wire command `0x0189`
(`$R/.../micommanager_userspace/include/adaptors/dtc_adaptor.h:31-101`,
`$R/.../src/objects/dtc.cpp:53-59`).

Sender-side framing, from `$R/.../DHAVN_AppMediaPlayer_Notifier.cpp:1126-1270`
(identical logic in Pandora and AhaRadio):

```
[0] = TP_ID >> 8   [1] = TP_ID & 0xff   [2] = payload byte length
[3] = opcode (only for TP IDs 0x48F and 0x485)
[4…] = UTF-16LE text (QString::utf16()), capped at 0x40 bytes
```

* Clear-TP (empty string) sends length 3 + two zero bytes for `0x48F`/`0x485`,
  length 2 + two zero bytes otherwise.
* TP ID per media source
  (`TPCanID[][]`, `$R/.../DHAVN_AppMediaPlayer_Notifier.cpp:45-74`): JUKEBOX
  `0x4E2`, USB `0x490`, CD/CD-DA/VCD `0x48D`, IPOD `0x48F`, BLUETOOTH `0x485`
  (`TP_HU_HF_CLU`), DVD-V `0x48E`.
* The opcode byte distinguishes the app on `0x48F`/`0x485`: IPOD `0x1`,
  Pandora `0x2`, Aha/BT `0x3`.
* DAB sends its station name **twice**, as TP `0x4B7` and as `0x4A7` (comment
  `//TP_CLU_DAB_HU`), same UTF-16 payload
  (`$R/.../AppDAB/src/DABAppEngine.cpp:1907-1937`).
* Gating matches `0x114`: cluster update on, no call, AV mode — or a clear.

Navigation's crossing-street (`0xF0`) and destination (`0xF4`) text rides this
same route (doc 39 §2); excursion 13 tallied **604 `LgeDBus_CANTPSendMsg`
calls from AppNavi** in one drive (`excursion13/x13_20261126_230743/
bus_tally.txt`), though the payload samples were not archived.

Other HU apps use these same two routes **[strings]/[car]**: `AppXMAudio`
SiriusXM channel info (`onSendXMDataToCluster*`, live in
`excursion4/x4_20261121_200438/logs/log.log`), `AppRadio` station name
(`sendStationNameToCluster`), `AppMobileTv`/DMB (`sendToClusterWhenAVChanged`),
`AppBtPhone` caller ID (`sendBTClusterHandler`, live in
`excursion4/x4_20261118_180214/log_during_watch.log:1003-1059`), and
`UIStateManagerDaemon` phone number / contact name / call state
(`SendPhoneNumberToCluster`, `ClusterACNCall`/`SOSCall`/`Ringing`/…). Their
exact payloads are not decoded — the framing above is the media apps' variant.

## 5. The parallel iBox route — `com.hkmc.cluster.*`

Android-side software reaches the same display through the iBox: Binder
`IClusterService` → `ClusterService` inside the iBox's micom daemon → iBox
MICOM → MM-CAN. `com.windriver.jar` exposes `NavigationCluster` (inner class
`TurnList`), `MyMusicCluster`, `PandoraCluster`, `AhaRadioCluster`,
`CdromCluster`, `UsbCluster`, `IpodCluster`, `DlnaCluster`, `BluetoothCluster`
and per-class listeners (`scratch/com.windriver.odex` strings). Real
transactions include `updateNavigationTBTInfo`, `updateTPTurnList`,
`updateTPCrossroadName`, `updateTPDestinationName` (matching AppNavi's
`0xF0`/`0xF4`), `updateNavigationSLIFNaviInformation`, and per-source
`updateMyMusic*`/`updateUsb*`/… families.

**`setTurnByTurnInformation` does not exist** in the odex — the method named in
`docs/18`/`docs/19` is a guess (header notes in those docs; `TODO.md:185`), and
`androidauto/ibox_app/.../ClusterManager.java:20-57` is a reflection wrapper
around a guessed name. The tool to close this —
`androidauto/ibox_probe` `classes()`, which prints the real method signatures —
has never been run on a live iBox.

## 6. Cluster→HU traffic

| Message | CAN ID | Known |
| :--- | :--- | :--- |
| Cluster feedback to navi | `0x5D7` | One live reception (excursion 13); payload unknown (doc 39 §2). *Decoded 2026-12-10: the cluster's trip computer (range, avg/instant mpg, odometer), doc 49 §2.1* |
| `CLU_CLU_HU_PE_01` | `0x531` | `C_DrivingModeState` received by `AppInfo` **[disasm]**; live in excursion 4 logs; payload layout unknown. *Corrected 2026-12-10 (doc 49 §2.3-2.4): `0x531` is `GW_DATC_P_05`, the outside temperature; `CLU_CLU_HU_PE_01` with the drive mode is `0x1DF`* |

## 7. Gating, versions, diagnostics

* `variant.AdvancedCluster` gates cluster content output
  (`docs/15_engineering_menu_reference.md:223`); runtime store
  `/app/data/uish/uish.db` is rewritten each boot from the MICOM `0204` reply
  (`SHIMS.md:70`).
* Cluster **versions** are readable from the DIS: `AppEngineering`/
  `AppMPAutoTest` request and display `CLU_Sw/Hw/Can Major/Minor` versions via
  `CQCANControllerTest_Can_Ver_data_send()` **[strings]** — but the numeric
  request/reply CAN IDs (`VER_REQ_CAN_ID`, `CLU_CAN_ID`) are not decoded.
* Cluster DTC: `B2955 - CAN Node Detection(Cluster) Fail` in UISM's table,
  readable via engineering-mode diagnosis (`docs/15:252-259`).
* The cluster has no address in the iBox's C-CAN diagnostic list
  (`docs/22_ibox_can_diagnostics_and_obd_architecture.md:42-45`) — it is not
  reachable from the iBox's diagnostic adapters.

## 8. Emulator status

*Updated 2026-12-06: g80emu has a `can0`.* §9.4 Layer 2 and §9.3 item 1 are
built (`SHIMS.md` R14, H15, 5.8, M10). Everything in this section was
observed in the emulator (instance 8, overlay `can_e2e`, OEM map card in the
SD slot, no user input); none of it is a car fact.

* **The shim.** `g80emu can-install` puts `g80emu_can.ko`
  (`emulator/shim/can_uart/`) in the overlay. It loads from an inittab
  `sysinit` line placed before `rc.sysinit`, registers `can0`
  (`ARPHRD_CAN`, can-dev) and drives a
  third `pci-serial` at `02:0a.0` as an ASCII link to the host. The host end is
  `emulator/can_sim.py`, which `g80emu run` starts on TCP
  `4566 + 100·(instance−1)`. It logs candump lines to `$RUN/can.log` and its
  control port (`+1`) injects frames (`g80emu can send|expect|last`). Guest
  test tool: `/usr/bin/cansend_g80` (`send` / `dump`). Re-run everything with
  `emulator/shim/can_uart/test_can_e2e.sh`.
* **Ordering.** `can0` is registered at 1.0 s after boot, before
  `DHAVN_UcsDaemon` (3.4 s), `uxlaunch` (3.7 s), UISM (5.9 s) and the QCAN
  apps (AppMediaPlayer 13.2 s). It must come before UcsDaemon: that factory
  daemon segfaults on the udev `add` event of any netdev without
  `ID_MODEL_ID` (`DHAVN_UcsDaemon/udevmon.c:160-161`). That happened in the
  emulator when the module was loaded live, or after `rc.sysinit` (which
  starts the daemon at line 101). On the car `can0` is built in and exists
  before udevd and UcsDaemon start. The factory `rc.local` (§1, lines 10-11)
  then sets 1 Mbit/s and brings `can0` up; both commands return 0.
* **§9.2 confirmed.** With no `can0`, every QCAN process logged
  `Initialize_raw_socket, Error in RAW socket ioctl() call!!!` (followed by a
  misleading `Init, Memory allocation failed !!!`): UIStateManagerDaemon,
  AppStandBy, AppMediaPlayer, AppRadio, AppIBox, AppXMAudio, AppPandora,
  AppInfo, AppCamera (9 processes in the last fresh `test_can_e2e.sh` run). With the shim, none of them logs it, and 9 raw sockets are bound
  to `can0` (`/proc/net/can/rcvlist_all`, all `rx_all` entries).
* **Frames the HU sent on its own** (first boot with the shim, first
  few minutes, as logged by `can_sim.py`): `11F` (every 2 s, e.g.
  `0F6A000000000000`; the first two bytes went up by 1 per frame), `12F` (e.g.
  `5500000000000010`), `197` (`FFFF00FFFFFFFFFF`, later
  `FFFF08FFFFFFFFFF`), `034` (`000000008000A000`), and **once each, within
  2 ms, the doc 39 nav set**: `123#000000C0FFFF0F64`,
  `115#08000000000A00F0`, `1E5#FFFC1F0FF30FFFFF`,
  `506#FFFFFF00FFFF0F00`. The sending process of each ID was not
  identified. No `114`/`1E3` was seen, because no media was playing. These
  are the emulator's timings, not the car's (`SHIMS.md` H15).
* **CAN-TP (Layer 1).** `micom_sim.py` names and decodes `0189` and no longer
  answers it. In the same boot it logged about 200 `0189` frames, all with TP ID
  `0x49B` and first payload byte `F4` (204 of the first 208), `F0` or `F1`,
  with all-zero text (`04 9B 03 F0 00 00`, `04 9B 04 F4 00 00 00`). The codes
  match doc 39's `Cross Name(0xF0)` / `Dest Info(0xF4)`; `0x49B` is not in
  §4's media table.
* **Not done yet:** the cluster pane (§9.3 items 2-3, inbound `0x8404`),
  layouts of the nav frames (doc 39 §5), and the meaning of injected
  `0x5D7`/`0x531` (§6). An injected frame reaches every `can0` socket in the
  guest, which proves only the transport.

## 9. Implementing a cluster stand-in in the emulator (guidance)

This section is the concrete design for `docs/42` Phase A, grounded in §1–§8
and the shipped `DHAVN_QCANController` / `micommanager_userspace` source. Per
`AGENTS.md`, every piece below lands as a `SHIMS.md` row in the same change
that introduces it, and the unattended run must be proven in `g80emu` before
any car excursion.

### 9.1 What the car has, what the emulator has, what the kernel already gives

On the car the built-in `micomspi` driver is *both halves of the MICOM
bridge*: it registers the `/dev/micom` chardev (the micom command protocol)
**and** the `can0` CAN netdev (`micom_register_can`,
`excursion2/.../dmesg_after.txt:755`), both multiplexed over the SPI link to
the MICOM MCU, which puts the CAN frames on MM-CAN. The emulator stands in
for the chardev half only (H4/R4: pci-serial `ttyS4` → `micom_sim.py`). QEMU
x86 has no SPI bus, so `micomspi` never probes: no `can0` (§8).

The guest kernel is ready for the missing half — verified in the booted
`vmlinux`: the SocketCAN core is built in (`CAN_RAW`, `CAN_BCM`,
`/proc/net/can`, echo-SKB helpers) and `can-dev` exports
`alloc_candev`/`register_candev`/`free_candev`. There is **no `vcan`
driver**, so the netdev must come from a new out-of-tree module.

### 9.2 What `QCANController` requires of a `can0`

From `$R/.../DHAVN_QCANController/src/DHAVN_QCANController_CANTxRx.cpp`
(`Init` → `Initialize_raw_socket` / `Initialize_bcm_socket`):

* a netdev **named exactly `can0`** — both sockets resolve the name with
  `SIOCGIFINDEX` and fail otherwise ("Error in RAW socket ioctl() call!!!",
  the string car probe runs logged when init failed; with no `can0` in the
  emulator, every QCAN app's init must fail the same way — confirmed in the
  emulator, §8);
* a RAW socket `bind` **and** a BCM socket `connect` on its ifindex;
* `CAN_RAW_LOOPBACK` explicitly set to 1 — so a loopback (vcan-style) netdev
  is *faithful*, not a shortcut: sent frames echo back onto the local
  sockets, as on the car.

Design consequence: an `alloc_candev()` loopback netdev named `can0`
satisfies QCAN with zero app changes, and host-injected frames (`netif_rx`)
reach every app that installed CAN filters (AppNavi's `0x5D7`, the media
apps). The netdev must exist **before UISM launches the apps** — each app's
QCAN `Init` runs once at startup (the R5 lesson: `g80-jogd` must start before
UISM for the same reason).

### 9.3 Layer 1 — cluster text via `micom_sim.py` (no guest change)

All cluster-bound *text* (§4 — track/artist, station names, caller ID, and
navigation's `0xF0`/`0xF4`) already reaches the emulator:
`LgeDBus_CANTPSendMsg` → `CMD_CAN_TP_SEND_MSG` (micom wire `0x0189`,
forwarded with **no response expected** — `processDBusCallNoResponse`,
`$R/.../dtc.cpp:53-59`) → `/dev/micom` → `micom_sim.py`. Today the sim logs
it as an unknown frame and — because `g80emu micom` starts it with
`--reply-all` (`emulator/g80emu:581`) — wrongly answers it with 16 zero
bytes as `0x8389`.

1. Teach `micom_sim.py` the frame: a `NAMES` entry (`0x0189` "CAN-TP Send
   Msg") plus a decode of the §4 buffer (TP ID, opcode, UTF-16LE text) into
   the log. Suppress the `--reply-all` reply for `0x0189`: the real path
   expects no response, and a fake `0x8389` may feed `handleEvent` garbage
   (check micom_manager's `handleEvent`/`g_CmdTable` before ever replying).
2. Render: a cluster pane (extend `carpanel.py`, or a small standalone
   host panel) showing the decoded text per TP ID — a live "what the cluster
   would display" view with zero guest changes.
3. Inbound text: micom event `0x8404` → `LgeDBus_EventCANTPMicomSend`
   (`dtc_adaptor.h`) is injectable today through the sim's existing control
   port (`send 8404 …`). micommanager's UDP sidecar on ports 45500/45460
   (`dtc.cpp:5-15`) is the other inbound candidate — characterize it before
   relying on it.

This layer alone exercises and displays most of §4, including doc 39's text
half — a host-side stand-in, preferred per SHIMS Rule 3, one §5 row in
`SHIMS.md`.

### 9.4 Layer 2 — the binary frames via `g80emu_can.ko` (guest module)

The binary frames of §2/§3 (and doc 39's `0x115` set) never touch
`/dev/micom`; `QCANController` writes them onto the `can0` netdev, which
must exist. Build it exactly like R13:

* `emulator/shim/can_uart/g80emu_can.c` in the freestanding style of
  `g80emu_gps.c` (host `clang --target=i686-linux-gnu -mregparm=3 …
  -Wa,-mrelax-relocations=no`, own `build.sh`) — **one module, two roles**:
  1. a vcan-style `can0`: declare the built-in exports (`alloc_candev`,
     `register_candev`, `free_candev`, `netif_rx`, `printk`, …), register a
     loopback netdev (`ARPHRD_CAN`, `ndo_start_xmit` = echo + forward);
  2. its own 16550 on a third `pci-serial` (behind the same bridge at
     `02:0a.0`, GPS owning `02:09.0`; host TCP 4566 — *correction 2026-12-06:*
     4565 is not free, it is the per-instance NBD port of the SD-card
     server, `emulator/g80emu:39`),
     unbound from `serial` and bound to itself in the init script, as
     `gps-install` does. The UART carries an ASCII line protocol between
     guest kernel and host: `T <id> <dlc> <hex…>` per transmitted frame
     guest→host, `R <id> <dlc> <hex…>` host→guest, parsed and `netif_rx`'d
     onto `can0`.
* Install with `g80emu can-install` cloned from `cmd_gps_install`
  (`emulator/g80emu:802`): module to `/lib/modules/g80emu/`, init script
  an inittab `sysinit` line before `rc.sysinit` (*as built:* not
  `S59g80emu_can`, because `l5:5:once:/etc/rc.d/rc 5` is not waited for
  and runs in parallel with `uxlaunch`, so an rc5 S-link races UISM, §9.2;
  and it must also come before `DHAVN_UcsDaemon`, §8), and `g80emu run`
  gains the `-chardev`/`-device pci-serial` at `02:0a.0`.
* Host side: extend `micom_sim.py` (or a small `can_sim.py` on port 4566):
  log and render `0x114`/`0x1E3` with the §2/§3 decode (OpState → source
  name, play time), and accept `send 114 …` / `send 5d7 …` lines for
  injection — the same control-port style as micom_sim.
* Rejected alternative: a netdev-only module plus a guest daemon bridging
  `/dev/ttyS5` (auto-bound `8250_pci`) to `can0`. Two guest artifacts instead
  of one, and the daemon cannot be the `g80-jogd` style Python 2.6 script —
  Python gained CAN sockets only in 3.3 — so it would be host-compiled C
  anyway (the R7 toolchain). The single module keeps everything at the
  driver/device boundary, per the `AGENTS.md` mandate.

`SHIMS.md` gets one R-row (module + init script) and one H-row
(`02:0a.0` → tcp 4566) in the same change. *As built:* R14, H15 (+ 5.8 for
`can_sim.py`) and M10 (§9.3 item 1).

### 9.5 Fidelity limits the rows must state

* The emulator `can0` has no MICOM MCU behind it: no bus errors, no ACKs, no
  retransmit, no arbitration; host injection is instantaneous. Real frame
  *timing* is only ever doc 42 Phase B's car capture, never the emulator's.
* The stand-in renders what the HU **sends**, not what the cluster **shows**;
  the two are only proven equal by Phase B's touch questions.
* `micomspi` never probing is unchanged: the built-in `micom` module's
  parameters (`/sys/module/micom/parameters/*`) remain reachable —
  `gps-install` already relies on that for `hw_version=8`.

### 9.6 What this unblocks

* Layer 1: a live cluster-text display for all media/phone/nav text (§4),
  immediately, with zero guest changes.
* Layer 2: `0x114`/`0x1E3` state (§2/§3), the nav binary frames (doc 39 §2 —
  `docs/40` Phase A becomes runnable as written), and host-side injection of
  `0x5D7`/`0x531` (§6), so cluster→HU handling can be exercised without a
  car.
* A host cluster panel combining both is then the emulator stand-in display
  that `docs/42` Phase A is after — the deliverable for trusting any
  cluster-facing retromod work before it goes near the vehicle.

## 10. What is *not* yet known

1. **Not one cluster frame has ever been captured on the wire.** Every decode
   above is source-derived; no sample confirms what the MICOM actually puts on
   MM-CAN (timing, ordering, transformation, or DLC quirks).
2. The `0x531` payload layout (beyond the field name) and the `0x5D7`
   semantics are unknown (§6). *Closed 2026-12-10 by doc 49 §2 (car-checked).*
3. The numeric CAN IDs of the cluster version request/reply are unknown (§7).
4. Whether DAB's second TP ID `0x4A7` (`TP_CLU_DAB_HU`) is cluster- or
   HU-display-bound is unknown (§4).
5. The payloads of `AppXMAudio`/`AppRadio`/`AppBtPhone`/UISM cluster traffic
   are not decoded (framing known only for the media apps' variant) (§4).
6. The real `com.hkmc.cluster` method signatures are unknown until
   `ibox_probe classes()` runs on a live iBox (§5).
7. Whether the cluster can be flashed at all from anything in this vehicle's
   toolset is unknown (no path exists from the DIS or iBox; §1).

Closing these gaps is the subject of
`docs/42_instrument_cluster_excursion.md`.
