# 49. Instrument cluster, round 2: what it tells the head unit, and what more we can do (2026-12-10)

Docs 41 and 45 treated the cluster as a **display** (text lines, media state, the nav frames of docs
39/43). This round finds that it is also a **data source**. Once a second the cluster puts its trip
computer on MM-CAN, and the head unit already receives it: range, average and instant fuel economy, and
the odometer. Next to it come vehicle speed, outside temperature and drive mode. All of it was checked
against the Excursion 18 bus capture (two drives, 2026-12-07) and the factory logs of earlier car visits.
None of it needs a single frame sent.

Evidence tags as in doc 36: **[car]** = measured on the car, **[code]** = factory binary (disassembly),
**[source]** = shipped debug source under `$R/usr/src/debug`. Captures: `excursion18/x18_*/can.log`
(T/R-marked candump, not in git because they hold places). Decoder: `tools/cluster/clu_frames.py` (§7).

---

## 1. Summary: the MM-CAN ids around the cluster

| Id | From → to | Content | Timing on `can0` | Evidence |
| :--- | :--- | :--- | :--- | :--- |
| `0x5D7` | cluster → HU | **trip computer**: range, avg and instant mpg, odometer (§2.1) | 1 s grid, only on change | [car] |
| `0x56E` | bus → HU | **vehicle speed, km/h** (§2.2) | 0.2 s grid, only on change | [car] |
| `0x531` | climate gateway (`GW_DATC_P_05`) → HU | **outside temperature** (§2.3). *Not* the drive-mode frame: correction to docs 36, 41, 45 | on change | [car + code] |
| `0x1DF` | cluster (`CLU_CLU_HU_PE_01`) → HU | **drive mode**, **low-fuel warning** (§2.4) | on change; once after each boot | [car log + code] |
| `0x11F` | HU (AppStandBy) → dash clock | `HU_CLOCK_P_01`: **time of day** for the analog clock (§3.1) | every 2 s | [car + source] |
| `0x12F` | HU (AppSettings) → dash clock | `HU_CLOCK_E_00`: 12/24 h, GPS or user time (§3.2) | every 1 s | [car + source] |
| `0x0C7` | dash clock → HU | `CLOCK_HU_E_01`: clock motor status | on change | [source] |
| `0x034` | HU (AppInfo) → climate | climate commands (rear, Smart Vent, auto defog). **Not a cluster frame** (§2.5) | on request | [code] |
| CAN-TP `0x485` op 1 / 2 / 3 | HU → cluster | caller number / caller name / BT audio title (§3.3) | per event | [car] |

## 2. What the head unit hears

### 2.1 `0x5D7`: the cluster's trip computer [car]

Eight bytes, big-endian bit order (MSB first), 487 + 156 frames in the two Excursion 18 drives:

| Bits | Field | Car values | Notes |
| :--- | :--- | :--- | :--- |
| 63-52 | **range** (distance to empty), 12 bits | 246 → 234 | display units; miles on this car [inferred: same unit code as the odometer, which is miles] |
| 51-50 | flags | always 0 | AppNavi tests them (`b1 & 0x0C`) [code]; meaning not traced |
| 49-48 | unit code | always 1 | 1 = miles / mpg [inferred]. AppNavi: 0 sets a flag, 1 clears it [code] |
| 47-38 | **average fuel economy** × 0.1, 10 bits | 13.5, 13.4, 13.3 (drive 1); 13.0, 13.1 (drive 2) | moves by 0.1 slowly, as an average does |
| 37-28 | **instant fuel economy** × 0.1, 10 bits | 3.8 … 46.2 | `0x3FF` = not shown (below about 10 km/h); `999` = the 99.9 cap; `0` = standing with the engine running |
| 27-24 | (zero) | always 0 | |
| 23-0 | **odometer**, 24 bits | 102562 → 102566 | miles on this car [owner: the odometer reads about 102,566 mi, 2026-12-10] |

The unit is **mpg, not L/100 km**, checked physically. Taking the median of the instant value against the
speed change over the previous second (`0x56E`), drive 1 gives: accelerating 6.5, steady 20.2, slowing
28.4, and fuel cut while coasting hits the 99.9 cap 15 times. Drive 2 gives 8.1 / 20.8 / 30.4. In
L/100 km, accelerating would read *higher* than steady.

Range and average agree with the tank. 246 mi at 13.5 mpg is 18.2 gal, and the G80's tank holds about
20 gal. Range then fell faster than the distance driven (8 mi of range for 2.5 mi in winter city traffic).
That is normal for an estimate that follows recent consumption.

**Odometer width, settled:** bits 23-16 were `0x01` in every frame, so the field is 24 bits (102,562 mi
at the start of drive 1). The owner confirmed on 2026-12-10 that the odometer reads about 102,566 mi
(§6 Q1). A 16-bit field would have read 37,026.

AppNavi is the only factory subscriber (doc 43 §4.1d). It copies the range word and the average word
with masks into an object (`0x809f7a8`); what it does with them was not traced.

### 2.2 `0x56E`: vehicle speed, km/h [car]

Byte 0 is the speed; bytes 1-7 were 0 in all 1,565 frames. The unit comes from the odometer: between
the two odometer steps that both lie inside drive 1, the integral of byte 0 (zero-order hold) is
**1.585 km**. One mile is 1.609 km, so byte 0 is **km/h** and the odometer counts **miles**. (Read as
mph, one odometer count would be 1.585 mi, which is not a unit.) Top speeds in the two city drives:
47 and 43 km/h. Doc 48 uses `byte 0 > 0` as "moving", which does not depend on the unit.

### 2.3 `0x531` = `GW_DATC_P_05`: outside temperature [car + code]

AppInfo's handler (`CanDataBind::CQCANControllerTest_Can_data_received`, branch `0x1b528`) logs
`[CAN] GW_DATC_P_05, setAmbientTempC/F` for this id. `NonAV_DataModel::getTempStr` formats it:

* byte 0: °C = raw × 0.5 − 41 (constants 0.5 and 41.0 at `0x33068`/`0x33080`), accepted up to `0xCA`;
* byte 2: °F = raw − 42 (`subl $0x2a`), accepted up to `0xB6` (= 140 °F);
* raw `0x00`, `0x01`, `0xFE`, `0xFF` = no value.

The car's display is in °F. It sends byte 0 = `0x00` (no value) and byte 2 = `0x4D`/`0x4C` = **35 °F /
34 °F** at midnight on 2026-12-07. The factory logs of earlier visits decode to 63 °F (Nov 16, 13:33),
56 °F (15:44), 46 °F (20:22), 58 °F and 53 °F (Dec 3, afternoon and evening). These are plausible
temperatures for the place and time.

**Correction.** Docs 36, 41 §6 and 45 §1.4/§2E called `0x531` `CLU_CLU_HU_PE_01` with the drive mode.
That name belongs to `0x1DF` (§2.4). The string sweep had paired names and ids by guess.

### 2.4 `0x1DF` = `CLU_CLU_HU_PE_01`: drive mode and low fuel [car log + code]

* **Drive mode** `C_DrivingModeState` = byte 6 & 7; AppInfo ignores 7 (invalid) (branch `0x1bb58`)
  [code]. Values from AppInfo's QML (`app/share/AppInfo/qml/subapp/NonAVMain.qml`,
  `onDrivingStateChanged`): **1 Normal, 2 Sport(s), 3 Eco, 4 Snow** [source]. The factory logs have
  **40 readings, all `1`**, one after each head-unit boot (Nov 16 and Nov 21) [car]: the car starts in
  Normal, as expected. AppInfo shows its drive-mode screen on a change (`REQUEST FG, DrivingMode`).
* **Low-fuel warning** = byte 5 bits 3-4: AppNavi shows or hides its fuel OSD (`m_LoweFuelWarning
  true/false`, doc 43 §4.1d) [code].
* It never appeared in the Excursion 18 capture, because the drive mode did not change and the frame
  only arrives on change (§2.6).

### 2.5 Climate frames (for completeness)

AppInfo also takes `0x131`/`0x132`/`0x133`/`0x134`/`0x150` = `GW_DATC_PE_02..05` [code]:

* driver and passenger set temperatures, °C and °F (`PE_02` bytes 0/2/4/6);
* AUTO, A/C, dual sync, ion clean, CO2 warning, blower, Smart Vent, auto-defog, rear climate, and the
  temperature unit (`PE_03`/`PE_05`);
* climate variants and diagnosis mode (`PE_04`).

It *sends* `0x034` (`sendReqRearOnOff`, `sendReqSmartVentOnOffSet`, `sendReqADSOnOffSet`,
`sendMenuOptionReserved` = `00 00 00 00 80 00 A0 00`, the frame doc 41 §8 saw in the emulator). Those are
commands to the climate controller, so they are out of bounds for us (doc 45 "Not possible or not wanted").

### 2.6 The head unit only hears changes [car]

Of 1,565 `0x56E`, 643 `0x5D7`, 4 `0x136` and 3 `0x531` frames received, **none** was identical to the
one before it. The gaps are whole multiples of the source period: `0x56E` 0.2/0.4/0.6 s, `0x5D7`
1/2/3 s. At a standstill nothing arrives. So the MICOM (or `micomspi`) forwards a frame only when it
changed. After a boot every id counts as changed once. That is why AppInfo logs the drive mode and the
temperature once per boot. Consequences for our code:

* A program that starts after boot does not learn the drive mode or the outside temperature until they
  change. It can take the last values from AppInfo's own lines in `/log_data/log/log.log`
  (`clu_frames.parse_appinfo_log`).
* "No `0x5D7` for 5 s" means "not moving or nothing changed", not "the cluster is gone".

## 3. What the head unit sends (new facts)

### 3.1 `0x11F`: the dash clock's time [car + source]

`DHAVN_AppStandBy/src/DHAVN_QCANControllerListener.cpp` sends `HU_CLOCK_P_01` with the id changed to
`0x11F` ("Update CanDB 12.03.03v", the old id `0x509` is commented out). It sends every 2 s while ACC is
on. The 17-bit seconds of the day sit at bytes 0-2 >> 7; the 11-bit offset is 0. Car:
`11F#A605000000000000` = 85,002 s = **23:36:42**, one second after the Excursion 18 logger started
(23:36:41). Doc 41 §8 saw this id in the emulator with no sender or meaning; its value rises by one
count every 2 s because it is the time of day. **The head unit is the dash clock's time source.**

### 3.2 `0x12F`: clock settings [car + source]

`DHAVN_AppSettings` (`QCANControllerListener::sendCAN_HU_CLOCK_E_00`, every 1 s; field table in
`DHAVN_AppSettings_CAN_Def.h`). Car `8A` = **24 h**, GPS time, GPS receiving, ETD request off. Emulator
`55 … 10` = 12 h, user time, no GPS, ETD requested (no clock answers in the emulator). The clock replies on
`0x0C7` (`CLOCK_HU_E_01`). AppSettings answers motor status 2 with its "motor error" pop-up.

### 3.3 Text slots, measured on the car [car]

When the micom manager (`MMus`) logs, `log.log` holds every micom frame the head unit sends: `MW to
Micom(n) : 01 89 …` is a CAN-TP send (doc 41 §4). Three car logs have them
(`clu_frames.py tp <log>` lists them; caller numbers and names stay hidden):

| TP id | Opcode | Text | Seen |
| :--- | :--- | :--- | :--- |
| `0x485` | 1 | caller number | Nov 18, during a call; cleared with `04 85 03 01 00 00` |
| `0x485` | 2 | caller name | same call; cleared with `04 85 03 02 00 00` |
| `0x485` | 3 | BT audio title | doc 45 (source only; no car sample yet) |
| `0x48F` | 1 | iPod title (clear seen) | Nov 16 |
| `0x4B6` | none | SiriusXM station name | Nov 21 |

**Correction to doc 45 §1.2a:** the car clears the XM line with `04 B6 00` (length 0, no text bytes),
not `04 B6 02 00 00`.

So the hands-free id `0x485` has three lines. During a call the cluster shows name and number. The
media line is the third.

## 4. What the cluster can show, from the iBox's API [strings]

The iBox's `com.windriver.odex` (`scratch/`) names the cluster's screens through its own route
(`com.hkmc.micom.ClusterService`). The screens are the cluster's, so this list is a fair catalog of
what the cluster can draw:

* **Navigation:** TBT and turn list, crossroad and destination names, `onHandleNaviSLIFInfo` (SLIF, read
  here as speed-limit information [guess]), `NaviCluster.updateTBTTrapInfo() fixedSpeed` (**speed-camera alert with its limit**),
  `sendDayNight`, `sendAlive`.
* **Media**, per source (MyMusic, USB, iPod, Bluetooth, DLNA, CD, Pandora, Aha, DMB): one file name or
  title, play status, repeat, random, scan, error status.
* **Phone:** `BluetoothCluster.sendCallerName`, `MozenPhoneCluster` call status and modem info, ACN / SOS
  call screens (UISM `ClusterACNCall` / `ClusterSOSCall`).

There is still no picture or free-form graphics route (doc 45). Speed limit and speed camera are nav
features (docs 43/44). `0x1E5` b7 looks like AppNavi's speed limit (doc 43, [guess]); the camera screen
is a lead for that work.

## 5. Cool things we can now do, best first

All of A-F only *listen*. A filtered `CAN_RAW` socket on `RX_IDS` (`0x5D7`, `0x56E`, `0x531`, `0x1DF`)
is the same kind of socket `apps/carplay/cp_hud.py` already opens (`CanSocket`). Nothing is sent, so
there is no risk to the cluster or the bus.

**A. Trip computer on the big screen, with a trip log ("Trip" app).** Large range, instant mpg (as a
bar), average mpg, outside temperature, odometer and drive mode on the 9.2" screen. Each trip is saved
on the card: start and end odometer, miles, minutes, average mpg, range used, lowest temperature. The
cluster shows one value at a time and forgets trips. The app keeps a history. Needs: `clu_frames.py`
(done), a cartridge app, and a parked check of the range against the cluster (§6 Q2).

**B. Fuel log without typing.** A fill-up shows itself: the range jumps up by 30 mi or more between
two drives. Log the odometer at each one and you get miles per tank, cost per mile (one price entered,
or none), and a tank-by-tank mpg history. The owner writes nothing down (AGENTS.md).

**C. Range guard ("Last Gas", `utilities/README.md` §7.6).** Real range from `0x5D7`, compared with
the distance to the nearest stations (the road-warrior POI database). Warn early, before the cluster's
low-fuel light (`0x1DF`), when range minus a margin is less than the distance to the second-nearest
station.
*CarPlay variant (lead, for the CarPlay owner):* iAP2 has `StartVehicleStatusUpdates` `0xA100`,
`VehicleStatusUpdate` `0xA101` (param 3 range in km, 4 outside temperature in °C, 6 range warning) and
`StopVehicleStatusUpdates` `0xA102`. It is declared by identification parameter 21
`VehicleStatusComponent`. These facts are from LIVI's `iap2-csm` (GPL-3.0, read only, no code taken).
With it the iPhone would know the car's real range and outside temperature. What iOS 18+ shows for a
gasoline car, and whether the phone accepts the component from this accessory, is not verified. Our
identification already retries without rejected parameters (`x6_carplay.py`), which limits the risk.

**D. Service reminders from the odometer.** For example "Oil change in 312 mi" on the launcher, from
an interval set once. The odometer is exact and arrives every drive.

**E. Eco score.** Instant mpg against speed gives a smoothness score per trip, shown when parked. The
best-ever score stays on the card.

**F. Performance timer.** 0-60 mph and 60-0 from `0x56E` (0.2 s grid, 1 km/h steps; about ±0.2 s)
cross-checked with the 1 Hz GPS (memory: GPS position source). Results are shown only after the car
stops, never during the run.

**G. Writes, if doc 45's Q3/Q4 car run goes well.** A trip summary or a reminder as a few seconds of
text on the cluster's media line ("Trip 12.4 mi · 18.2 mpg"). It uses the doc 45 A "follow the
factory send" rule, so it never fights the factory text.

**Not recommended:**

* Using the caller-name or number lines (`0x485` op 1/2) for messages: the cluster would show a call
  screen.
* Driving the dash clock (`0x11F`): AppStandBy resends the real time every 2 s, so the hands would
  hunt; the clock has a motor and a motor-error path.
* `0x034`: it commands the climate control.

## 6. Open questions, cheapest check first

| # | Question | Cheapest way |
| :--- | :--- | :--- |
| Q1 | ~~Odometer 24-bit or 16-bit?~~ | Closed: 24 bits, miles. The owner reads about 102,566 mi (2026-12-10, §2.1) |
| Q2 | Is the range in miles, and does the cluster's average mpg read 13.x? | Trip app's first parked run: show the decoded range, ask one Yes/No touch question "Same range on the cluster?" |
| Q3 | ~~Drive-mode numbers~~ | Closed: 1 Normal, 2 Sport, 3 Eco, 4 Snow (§2.4, AppInfo QML) |
| Q4 | Flag bits 51-50 of `0x5D7` | Watch them when the low-fuel light comes on (one capture near empty) |
| Q5 | What AppNavi does with range (`obj+0x10`) | Disassembly, no car |
| Q6 | Does iOS accept `VehicleStatusComponent` from this accessory, and what does it show? | CarPlay session in the car with the component added (CarPlay owner) |

## 7. Tools added

* `tools/cluster/clu_frames.py` (Python 2.6 and 3, standard library, sends nothing): decoders for
  §1's ids, `describe(id, data)`, the `TripSummary` of a candump log, CAN-TP decode of `MMus` log lines
  (caller fields hidden by default), `parse_appinfo_log` (§2.6). CLI:
  `decode <id> <hex>`, `summary <candump.log>`, `tp <log> [--show-phone]`, `selftest`.
* `tools/cluster/test_clu_frames.py`: self-test on Python 3 (and 2.7 with `CLU_TEST_PY`), `py26_lint`,
  "imports nothing that can send", the emulator decoder hook, and on a machine with the Excursion 18
  captures the §2.2 calibration (every odometer step 1.45-1.75 km of speed) and §2.6 (no repeated
  frames). 13 checks, green.
* `emulator/can_decoders.py` now passes these ids to `clu_frames.describe`, so `can_sim.py --decoder`
  prints, for example, `CLU trip computer: range 246 mi, avg 13.5 mpg, …` and `HU_CLOCK_P_01 clock time:
  23:36:42`. This is a log decode only: no emulator behaviour changed, so `SHIMS.md` needs no row.

## 8. The cluster ECU, and whether it can show a map (2026-12-10)

### 8.1 What the cluster is

* **"Super Vision" cluster, Hyundai part family `94011-B12xx`**: analog speedometer and tachometer with
  a **7-inch TFT-LCD** between them. Source: NHTSA recall 16V-575 (Hyundai recall 147, 2015 Genesis DH
  with this cluster): part `94011-B1200`, ROM 20.03.00 → 20.03.02 [doc]. Used-parts listings put
  `94011-B1220` in 2017 G80s [web, unverified for this car]. Supplier not found; the label on the
  housing would say.
* **A CAN node and nothing else, as far as the head unit sees.** B2955 on MM-CAN, 1 Mbps (doc 41 §1).
  A forum post puts the DH cluster on C-CAN too [web, unverified]. Everything the head unit sends it is
  CAN: binary frames (`0x114`, `0x115`, `0x123`, `0x1E5`, `0x506`, `0x11F`, `0x12F`) and CAN-TP text
  (`0x485`, `0x48F`, `0x49B`, `0x4B6`) (docs 39, 41, 43, §3). Turn guidance is a numeric kind; the
  cluster draws the icon from its own set (doc 43 §4.1c: "no icon-name table on the CAN path") [code].
* **Its software is dealer-reflashable:** GDS "ECU Upgrade" → "Cluster Module (CLU)" [doc, recall
  16V-575]. That recall fixed a cluster that lit every warning light, misread speed, lost illumination
  and turn signals, and garbled the odometer. **The cluster is safety-relevant: we do not flash it.**
* Its software and hardware versions can be shown from the head unit (`CLU_Sw/Hw` in
  `AppEngineering`, doc 41 §7); the request ids are not decoded.

### 8.2 A real map in this cluster: not feasible

* **No video input is known.** Cars that show a map in the cluster generally render it in the head
  unit and send it as video over a dedicated cable to a cluster built to show it [general, not checked
  for Genesis]. Nothing in this head unit sends the cluster a picture.
* **CAN cannot carry one.** A 1 Mbps bus at 100 % load moves about 55 KB/s of CAN-TP payload (7 bytes
  per ~130-bit frame). A 400×240 one-bit picture is 12 KB, so about 4 pictures a second while taking the
  whole bus from the HUD, cluster and audio traffic. Colour would take seconds per picture. And the
  head unit's CAN-TP path runs through the MICOM (doc 41 §4), which is slower still.
* **No command to draw a picture is known.** Every message we have decoded carries codes, numbers or
  text. A new command would mean changing the cluster's firmware: excluded by §8.1.
* **Swapping in a newer digital cluster** (2021+ G80): a different generation, wiring and message
  set, and the cluster holds the odometer. No kit exists for the DH that we could find. Not
  recommended.

### 8.3 What comes closest

1. **Turn-by-turn from CarPlay on the cluster's own navigation page:** arrow, distance bar and turn
   kind, from the same frames the HUD relay sends (doc 43; the car showed cluster arrows with the
   factory map, doc 43 §4.1b). The owner's manual: when the HUD shows turn-by-turn, the cluster LCD does
   not.
2. **The next street name** under the arrow: AppNavi's CAN-TP `0x49B` opcode `F0` (doc 43 §4.1b). The
   relay could fill it from the phone's route guidance (doc 43 §4.1a, "a later relay version").
   Both items are what the Excursion 22 card (docs/50, built 2026-12-11) checks on the car.
3. **CarPlay's own cluster map stream** exists: in the car the iPhone proposed the `altScreen`
   feature at session setup (doc 13 §17.4, at 7.5 s), and LIVI declares a second "cluster" display in `/info`
   and receives a second video stream [read for facts only, doc 46]. With no screen behind the wheel
   the only place to show it is the 9.2" display, or a small screen added to the car.
