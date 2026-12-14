# 36. DIS Visibility into Park State and Front Passenger Seat Occupancy (2026-12-01)

Goal: determine whether the 9.2" DIS head unit (`DH17MY.USA.SOP.210318.001`) can read:
1. Whether the car is in **Park** (for driver-distraction gating in `apps/` games).
2. Whether **anyone is in the front passenger seat**.

Evidence tags: **[source]** (firmware debug tree under `$R/usr/src/debug` and repo files), **[disasm]** (`objdump` of `$R/app/bin/*`), **[strings]** (`strings` on shipped `$R/app/bin/*` and `navi_apps/Bin/AppNavi`), **[car]** (captured car excursion logs), **[inferred]**. Firmware root `$R` = `~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs`. No files on the unit or emulator were modified or executed in this investigation.

---

## Summary

| Question | Can DIS read it? | Primary interface(s) on DIS | Key caveat |
| :--- | :--- | :--- | :--- |
| **1. Is the car in Park?** | **Yes** (driving-restriction / parking interlock) | Session D-Bus: `UIStateManagerDaemon` `EVT_DRS_SHOW`/`EVT_DRS_HIDE` (`600`/`601`) and `com.lge.car.micom /SysInfo` (`LgeDBus_AskSysLastStatus`, `LgeDBus_EventCarIFStatus`); also `can0` (`0x158`, `0x16A`) and GPS (`SetGPSRawData`) | MICOM `CarIF M[3]` is the factory driving-restriction interlock, observed flipping `1 -> 0` at boot and `0 -> 1` before `IGN OFF` on the car; whether `M[3]` tracks shifter `P`, EPB, or wheel speed has not yet been isolated on the vehicle |
| **2. Is anyone in the front passenger seat?** | **No evidence on DIS** (not present in any DIS subsystem) | None on MICOM, `can0` (`MM-CAN`), or MOST | DIS only attaches to `MM-CAN` (multimedia/comfort); occupant weight (`ODS`), passenger seatbelt, and airbag (`ACU`, `07A0`) live on `C-CAN` / `Body CAN`, which only the iBox touches |

---

## 1. Reading Park / Driving-Restriction State on DIS

DIS has three overlapping layers that expose parked vs. driving status. All three run on the session D-Bus or Linux SocketCAN inside the `meego` user session where our `apps/` shell (`AppXMData` replacement) runs.

### 1.1 UISH Driving Restriction Events (`EVT_DRS_SHOW` / `EVT_DRS_HIDE`)

`UIStateManagerDaemon` tracks MICOM Car I/F mode `0x03` and broadcasts driving-restriction transitions over the session D-Bus interface `com.lge.car.afw.iface` on `/event` (`BroadcastEvent((iiiiay)i)`) **[disasm, car]**:

* `EVT_DRS_SHOW = 600`: driving restriction started (not parked / driving mode) **[source: `DHAVN_AppFramework_Def.h:825`]**.
* `EVT_DRS_HIDE = 601`: driving restriction ended (parked) **[source: `DHAVN_AppFramework_Def.h:828`]**.
* Related constants in `apps/specs/evt_ids.json`: `EVT_DRS_ON = 3200`, `EVT_DRS_OFF = 3201`, `EVT_REAR_GEAR_ENGAGED = 3204`, `EVT_REAR_GEAR_REMOVED = 3205` **[source]**.

Verified on the real car in `excursion4/x4_20261121_200438/logs/log.log` **[car]**:
* Line 30156–30164: `CarIF M[3]S[0]` -> `OnHandleDrsShow` -> `EventFlow >>>2 ID[600],S[APP_UI_MANAGER],T[APP_ALL]`.
* Line 34304–34321: MICOM sends `83 90 00 02 03 01` -> `CarIF M[3]S[1]` -> `OnHandleDrsHide` -> `EventFlow >>>2 ID[601],S[APP_UI_MANAGER],T[APP_ALL]` (explicitly delivered to `AppXMData`, the slot our shell owns).

Our shell in `apps/shell/shell_main.c:316-338, 388-394` already subscribes to `/event` `BroadcastEvent` and passes every event to `shell_on_event(...)` **[source]**. However, `BroadcastEvent` only emits transitions, so relying on it alone misses the initial state at boot until the first gear/parking change.

### 1.2 MICOM `/SysInfo` D-Bus (`com.lge.car.micom`)

For **initial state at startup** plus live updates without depending on UISH policy, apps (`AppSettings`, `AppCamera`, `DHAVN_WM`) query `micommanager_userspace` directly on the session bus **[source]**:

* **Service / Object / Interface:** `com.lge.car.micom` / `/SysInfo` / `com.lge.car.micom.sysinfo` **[source: `sysinfo_adaptor.h:25-39, 103-107`]**.
* **Synchronous query:** `LgeDBus_AskSysLastStatus()` (MICOM wire command `0x0202`, reply `0x8202`, returns 3-byte `QByteArray`) **[source: `sysinfo_adaptor.h:37-39`, `sysinfo.cpp:26-31`]**.
  * Byte layout in `DHAVN_AppSettings/src/DHAVN_AppSettings_SaveSettings.cpp:3311-3362` (reads bytes 1–2 as little-endian `uint16_t` `car_if_value`, where `newData.at(18)` / payload byte 2 is the low byte) **[source]**:
    * `0x0001` (bit 0): `ACC`
    * `0x0002` (bit 1): `ALT`
    * `0x0004` (bit 2): `ILL`
    * `0x0008` (bit 3): **`PARKING`** (`1` = parked)
    * `0x0010` (bit 4): **`REAR_GEAR`** (`1` = reverse)
    * `0x0020` (bit 5): `AUX`
    * `0x0100` (bit 8): `AUTO_LIGHT`
    * `0x0200` (bit 9): `IGN`
    * `0x0400` (bit 10): `REAR_MONITOR_L`
    * `0x0800` (bit 11): `RSE_LOCK`
    * `0x1000` (bit 12): `REAR_MONITOR_R`
  * Observed on the real car in `excursion4` (`log.log:30133`): `MICOM to MW(7) : 82 02 00 03 03 23 0b` (`b0=0x03`, `b1=0x23`, `b2=0x0b` = `ACC | ALT | PARKING`) **[car]**.
  * Note: the emulator already models this reply in `emulator/micom_sim.py:88-93` (`0x0202: bytes([0x00, 0x22, 0x03])` — note `0x08` is currently `0` in that default canned reply) **[source]**.
* **Live signal:** `LgeDBus_EventCarIFStatus(uchar mode, uchar status)` (MICOM wire event `0x8390`) **[source: `sysinfo_adaptor.h:103-107`, `sysinfo.cpp:139-145`]**:
  * `mode == 0x03` (`PARKING`): `status == 1` -> `OnHandleDrsHide` (`EVT_DRS_HIDE`, `"Parking is on - Parking Mode"`); `status == 0` -> `OnHandleDrsShow` (`EVT_DRS_SHOW`, `"Parking is off - Driving Mode"`) **[disasm: `UIStateManagerDaemon` `0x8151e26..0x8151f10`, car]**.
  * `mode == 0x04` (`REAR_GEAR`): `status == 1` -> reverse engaged; `status == 0` -> reverse disengaged **[disasm: `UIStateManagerDaemon` `0x8151f15`, `AppCamera` strings]**.

#### Caveat: what `CarIF M[3]` (`PARKING`) physically measures

Factory localization strings (`STR_SETTING_SCREEN_DRS_INFO` in `AppSettings_en.qm`, `STR_MEDIA_IMAGE_DRIVING_REGULATION` in `MediaPlayer_en.qm`, `STR_XMDATA_DRS_WARNING` in `AppXMData_en.ts`) all read *"Unavailable while Driving. Please try again after parking the vehicle."* **[strings, source]**. However:
* In `excursion4/x4_20261121_200438/logs/log.log:30133, 30156, 30169, 34304, 34331`, `AskSysLastStatus` initially had `0x08` set, `M[3]S[0]` arrived `0.77 s` after MICOM boot, and `M[3]S[1]` arrived `0.47 s` before `IGN OFF` **[car]**.
* Whether the 2017 G80 MICOM asserts `CarIF M[3]` strictly from **transmission shifter `P`**, **EPB (electronic parking brake)**, or **vehicle speed == 0** has **not** yet been isolated on the real vehicle **[inferred]**.

### 1.3 SocketCAN (`can0`) and GPS Speed on DIS

On the real DIS, Linux exposes a SocketCAN network interface `can0` bridged over SPI by the MICOM kernel driver (`micomspi spi0.0: micom_register_can: CAN netdev registered` in `excursion2/card/x2_20261116_133457/roleswitch/dmesg_after.txt:755`; `can0 -> ../../devices/virtual/net/can0` `UP RUNNING NOARP` in `excursion1/probe/usb/20261116_115530/06_net.txt:2-57`; configured in `etc/rc.d/rc.local:10-11` as `ip link set can0 type can bitrate 1000000`) **[car, source]**.

`DHAVN_QCANController` (`usr/src/debug/DHAVN_QCANController/src/DHAVN_QCANController_CANTxRx.cpp:152-189`) reads `can0` with standard `socket(PF_CAN, SOCK_RAW, CAN_RAW)` and `CAN_BCM` **[source]**. Disassembly and strings of DIS apps show every CAN ID used on `can0`:

* **`UIStateManagerDaemon`** filters `0x121`, `0x136`, `0x158`, `0x155` (`0x8152fd9..0x8152fee`) **[disasm]**:
  * `0x158` (`344` decimal): checks `(data[0] & 0x54) != 0` (`0x81506e4`, `0x8150793`) and logs `"Driving Restriction is enabled"` / `"disabled"` (`0x823b1a4` / `0x823b1f0`), though the actual `EVT_DRS_SHOW`/`HIDE` broadcast comes from `OnMicomCarIFStatusEvent` mode `3` **[disasm]**.
  * `0x136`: `PGS_State` (Parking Guidance System, `(data[0] & 0x0f)` != `0`/`0xf` -> `EVT_REAR_GEAR_ENGAGED` if variant matches) **[disasm, strings]**.
  * `0x121`: `AVM_View` (`data[0] & 0x1f`) **[disasm, strings]**.
  * `0x132` (logged as `"CAN ID 341"`): reads `data[1]` bits 4 and 5 **[disasm]**.
* **`AppCamera`** filters `0x121`, `0x126`, `0x136`, `0x16A`, `0x1EB` (`0x806a6db..0x806a70c`, `0x806be21..0x806be47`) **[disasm]**:
  * `0x16A` (`GW_CarInfo_PE`): reads `data[7]` bits `2..3` and `4..5` (`0x806675b..0x806676e`, alongside `DDM` door/mirror/trunk status) **[disasm, strings]**.
  * Also logs `[CAM_SYNC] Gear is P now. Skip!!` (`0x805cda3`), `Requested Last Status of Rear Gear`, and `[Micom carIfStatus] Rear gear on/off` **[disasm, strings]**.
* **`AppInfo`** filters `0x131`, `0x132`, `0x134`, `0x150`, `0x1DF`, `0x531` (`GW_DATC_PE_02..05`, `GW_DATC_P_05`, `CLU_CLU_HU_PE_01` `C_DrivingModeState`, `GW_AMP_PE_01`) **[disasm, strings]**. *Pairing from its handler (doc 49 §2.3-2.5): `0x531` = `GW_DATC_P_05` outside temperature, `0x1DF` = `CLU_CLU_HU_PE_01` drive mode; it also filters `0x133` and `0x034` (its own climate commands).*
* **`AppSettings`** (`DHAVN_AppSettings_CAN_Def.h`): `0x12F` (`HU_CLOCK_E_00`), `0xC7` (`CLOCK_HU_E_01`), `0x509` (`HU_CLOCK_P_01`), `0x1C0` **[source]**.
* **`AppNavi`**: filters `0x5D7` (`1495` observed in `excursion13/.../log_context.txt:104`), and emits 1 Hz GPS fixes (`SetGPSRawData` on `com.dhavn.mostmanager.qtdbus`, observed in `excursion13/.../SUMMARY.txt:3-4`) which can serve as an independent motion check (`speed == 0`) **[car, strings]**.

---

## 2. Reading Front Passenger Seat Occupancy on DIS

**No DIS subsystem exposes front passenger seat occupancy, weight, buckle, or airbag status.**

Exhaustive checks across DIS firmware and excursion logs:
1. **DIS binaries & debug sources (`$R/app/bin/*`, `$R/usr/src/debug/*`, `navi_apps/Bin/AppNavi`, `$R/app/share/*`):** zero occurrences of `occupant`, `ODS`, `seatbelt`, `seat_belt`, `buckle`, or `airbag` **[strings, source]**.
   * `APP_SEAT_CONTROL` (`AppSeatControl` in `DHAVN_AppFramework_Def.h:200` and `AppEngineering`) and `seatcontrol_OSD_String` in `AppInfo` are rear/comfort seat controls, not front occupant detection **[strings, source]**.
   * `STR_HVAC_strPassenger` / `qs_passengerTemp` in `AppInfo` (`DHAVN_AppFATC_main.qml`) is only the passenger-zone climate setpoint temperature **[source]**.
2. **MICOM (`micommanager_userspace` & `UIStateManagerDaemon`):** `SysInfoAdaptor`, `SystemAdaptor`, `micom_manager_table.cpp`, and `OnMicomCarIFStatusEvent` (`mode 0..13`) contain no seat or occupant fields **[source, disasm]**.
3. **MOST (`DHAVN_MOSTManager`):** none of the registered FBlocks (`HMI`, `Diagnosis`, `IBOX`, `Telephone`, `Navigation`, `AuxIn`, `Bluetooth`, etc. in `DHAVN_MOSTManager_Adaptor.h`) expose seat occupancy or airbag state **[source]**.
4. **Bus topology (`MM-CAN` vs `C-CAN` / `Body CAN`):**
   * DIS `can0` connects only to **MM-CAN** (`UIStateManagerDaemon` DTC strings `B2800 - MM CAN Bus Off`, `B2803..B2957` nodes: `AMP`, `DATC`, `iBox`, `CCP`, `RRC`, `Cluster`, `HUD`, `Clock`, `Front Monitor`, `Rear Monitor-L/R`) **[strings]**.
   * Occupant Detection (`ODS`), passenger seatbelt buckle, and the Airbag Control Unit (`ACU`, diagnostic ECU `07A0`) live on **`C-CAN` / `Body CAN`**, not `MM-CAN`. Only the **iBox** is wired directly to `C-CAN` (`can0`, 500 kbps) and `Body CAN` (pins 9/10 on its 32-pin connector; `findings.md:663-667`, `docs/22_ibox_can_diagnostics_and_obd_architecture.md`), and even the iBox's `TM_HSCANAdapter` API exposes speed/gear/odometer/VIN/DTCs rather than occupant status **[source, inferred]**.

It remains *unverified on the wire* whether the Central Gateway (`CGW`) happens to mirror any unconsumed seat/buckle frame onto `MM-CAN` (`can0`) that stock DIS apps ignore, though there is no indication in DIS firmware that such a frame exists **[inferred]**.

---

## 3. Recommended Approach & Next Verification Step

For driver-distraction gating in `apps/` games:
1. **Park detection (usable immediately):** have `apps/shell` query `com.lge.car.micom /SysInfo com.lge.car.micom.sysinfo.LgeDBus_AskSysLastStatus` once on startup (read bit `0x08` of byte 2) and track live changes from `LgeDBus_EventCarIFStatus` (`mode == 3`) or UISH `EVT_DRS_SHOW` (`600`) / `EVT_DRS_HIDE` (`601`), forwarding the parked boolean to child apps.
2. **Optional short read-only car probe (recommended before relying on Park semantics or ruling out CGW pass-through):** on the next car visit, record `AskSysLastStatus`, `EventCarIFStatus`, and raw `can0` frames (`PF_CAN` / `SOCK_RAW`, including `0x158` and `0x16A`) while toggling:
   * Shifter `P -> R -> N -> D -> P`
   * EPB (parking brake) engage/release in `P` and `D`
   * Sitting in / leaving and buckling / unbuckling the front passenger seat (to verify once and for all whether `CGW` forwards any occupant bit onto `MM-CAN`).
