# 29. CarPlay UI slot: tile, launch, foreground (2026-11-24)

Scope: how a CarPlay app on the head unit gets a home-menu tile, is launched and foregrounded by UISM (`/app/bin/UIStateManagerDaemon`), and stays usable. Video decode and touch are covered elsewhere. Starting point: doc 13 §10 (option A = Pandora slot, app 27) and doc 14 §5.3 (Aha foreground gate).

Evidence tags: **[source]** verified from the factory debug sources (`rootfs/usr/src/debug/`), **[disasm]** verified from disassembly of the shipped binary, **[inferred]** reasoning not yet checked, **[emulator]**/**[car]** observed there.

Firmware root used below: `~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs` (`$R`).

Disassembly: capstone over the shipped `app/bin/UIStateManagerDaemon` (build id `d182f8b9…`; the `.debug` file is a different build, doc 14 §5.3). Addresses below are in the shipped binary. Nothing in this document was run in the emulator or the car in this pass.

## 1. How the Pandora front-USB tile is enabled (question 1)

Chain, end to end:

1. **AppMediaPlayer → UISM `EVT_IPOD_MOUNTED` (3001)** when the iPod controller reports a new Apple device on port 1 (`AppMediaPlayer_EngineMain::IPodDeviceConnected`, `DHAVN_AppMediaPlayer_EngineMain.cpp:5645-5705`, payload `APP_EVENT_IPOD_DATA_T` with `usbPort`) **[source]**. UISM `OnHandleIPodPluged` (log string "OnHandleIPodPluged P[%1]", code at `0x80d9094`) sets **`P+0x04 = 1`** when `usbPort == 1` (`P` = UISM's Utils state object at `[engine+0x1628]`; `P+0x05` for port 2) **[disasm]**.
2. **AppMediaPlayer → UISM `EVT_IPOD1_ENABLED` (904)**, payload `EVT_DEVICE_ENABLE_DATA_T` (96 bytes: `ucAvModeState` @0, `bMediaEnable0..7` @4..11, `cstrDeviceName` @12; DWARF of `AppMediaPlayer.debug`), sent by `notifyEnableMedia` (`DHAVN_AppMediaPlayer_EngineMain.cpp:4692-4764`) **[source]**.
3. UISM `OnHandleIPod1Enabled` (`0x810e1d6`): when the country variant `[engine+0x1674] == 1` (North America; same field doc 14 §5.3 calls "variant"), it **overwrites `bMediaEnable1` and `bMediaEnable2` of the payload with `P+0x04`** (`0x810e4a5-0x810e4ca`), then calls `Utils::SetIPod1Enable` (`0x815be30`) **[disasm]**.
4. `SetIPod1Enable` stores per-mode availability as 3 (available) / 2 (not): `P+0x68` ← `bMediaEnable0` (mode 11 `MODE_STATE_IPOD1_AUDIO`), **`P+0x6c` ← `bMediaEnable1` (mode 12 `MODE_STATE_IPOD1_PANDORA`)**, next ← `bMediaEnable2` (mode 13, Aha iPod1) (`0x815c02b-0x815c15e`) **[disasm]**.
5. The Pandora check used by the tile key, `0x815aadc` (`IsValidPandoraIPod1`), returns true iff **`P+0x04` (iPod 1 plugged) && variant == 1 && `P+0x6c == 3`**, with an extra veto when `[engine+0x13b0] == 7` and `0x81597fa` is true (meaning of field `0x13b0` not identified) **[disasm]**. The same flags feed `tMediaEnable.bPandoraIPod1` in `EVT_MEDIA_ENABLED` (900) to the home menu, which shows the tile only inside `if (bIPod1Connected)` (`DHAVN_AppHomeScreen_AppEngine.cpp:1594-1620`) **[source]**.

So on a North American unit **"Pandora front" = "an Apple device that the factory iPod stack accepted is on the console port"**. Nothing checks for the Pandora app on the phone. The phone has to get through the factory iAP1 identification and authentication first; on the car it does (`ipod1Authorised() true`, doc 13 §12.1, and `excursion8/x8_20261117_122818/ipod_log_tail.txt`) **[car]**.

### 1.1 It does not survive the role switch

- The factory detector (`CDeviceDetector::iPodDeviceDetectedSlot`, `DHAVN_IPodController_deviceDetector.cpp:233-283`) emits `iPodDeviceDisconnected` on any udev `remove` on its port once no Apple device is left (`isAppleDeviceConnected()`), and AppMediaPlayer then sends **`EVT_IPOD_REMOVED` (3002)** to UISM (`IPodDeviceDisconnected`, `EngineMain.cpp:5761-5815`) **[source]**.
- The role switch makes the phone leave the host bus: `roleswitch/session.txt` of the car run says `phone left the bus: True` at 0.18 s, and the factory stack re-authorised the phone after the switch back (`ipod_log_tail.txt` 12:30:57-12:31:01) **[car]**. The UISM side of that run was not logged.
- UISM `OnHandleIPodRemoved` (`0x80ff6d0`) for port 1: **`P+0x04 = 0`**, `SetIPod1Enable` with an all-zero payload (so `P+0x6c = 2`), an "IPOD" removal OSD, and **if the current AV mode is 11, 12 or 13** (iPod audio, iPod Pandora, iPod Aha) it leaves that mode: either a launch with entry 6 (`0x80fc2a6`) or `0x8136196` (`0x80ffad2-0x80ffb6e`) **[disasm]**; what entry 6 / `0x8136196` show on screen is **[inferred]**: another source or AV off, in both cases not our app.
- Consequence: after the switch the Pandora tile disappears, `EVT_KEY_SOFT_PANDORA` with state 152 fails the check, and if our app was entered through state 152 before the switch, UISM takes the AV mode (and most likely the screen) away as the phone leaves the bus **[disasm + inferred]**. Option A as written in doc 13 §10.2 therefore does not work for a CarPlay session; it works only for a pre-switch "launcher" moment.

## 2. Can the app ask for the foreground itself? (question 2)

`DualDisplayStateEngine::OnHandlePandoraKey` (`0x81022a6`) **[disasm]**:

1. `0x81595be(P, 27, display)`: country/app gate (`0x81594e0` switches on the app id and the country variant `[engine+0x1674]`, then `0x8070a76(app)`); on failure a popup.
2. `0x80c9a80(display)`: display must be 1, 2 or 6.
3. Switch on the entry state: 152 (iPod 1) → `0x815aadc`; 153 (iPod 2) → `0x815ab42` (`P+0x05`, `P+0x7c`); 151 (Bluetooth) → `0x815aba8`; anything else (150) → `0x815ac6a` (`GetAvModePandora`, only valid while a Pandora AV mode is already current) and `0x80fc2a6`. Pass → launch `0x80fb2fa`.

The handler never reads the event's source app. So app 27 can send `EVT_KEY_SOFT_PANDORA` (159) itself, as doc 14 §5.3 proved for app 33 in the emulator **[disasm; for app 27 not tried]**. But it is accepted only while the entry state's check passes, and for an iPhone none does after the role switch (§1.1 and §3.1).

`OnHandleXMDataKey` (`0x80f9c74`, §4) and `OnHandleEManualKey` (`0x80f98d0`) do not read the source either **[disasm]**. Whether `HandleEvent` filters some events by source before the switch is not known; doc 14 §5.3 saw event 1103 from a non-registered app 8 dropped. Test this in the emulator first (§7).

## 3. Other slots

### 3.1 Bluetooth Pandora (151) and Bluetooth Aha (211): not for an iPhone

`0x815aba8` (Pandora BT) is byte-for-byte the same check as `0x815b5a0` (Aha BT, doc 14 §5.3): variant == 1, the `[engine+0x13b0] == 7` veto, then **`P+0xae` (`bAndroidDevice`) && `P+0xa5` (`bA2DPConnected`)** **[disasm]**. The factory Bluetooth app reports an iPhone with **`bAndroidDevice[0]`** (`excursion1/probe/sd/20261116_115150/10_logs_ipod.txt:80`, "User's iPhone") **[car]**. And iOS sends `disableBluetooth` during the CarPlay session (doc 13 §17.6) **[car]**. Both Bluetooth entries are closed to an iPhone. They stay the right slot for Android Auto (doc 14).

### 3.2 Native CarPlay / projection identity: not implemented in this UISM

- The enums exist in this build's DWARF (`AppHomeMenu.debug`): `EVT_CONNECTED_CAR_MOUNTED/ENABLED/REMOVED` 2800-2802, `EVT_KEY_SOFT_CARPLAY` 2803, `EVT_KEY_SOFT_ANDROID_AUTO` 2804, … `EVT_CONFIRM_PROJECTION` 2825; `APP_PROJECTION` 38, `PROJECTIONDAEMON` 39; `eAPP_CARPLAY_*` 400-411; `MODE_STATE_CARPLAY_AUDIO` 58 **[DWARF]**.
- `DualDisplayStateEngine::HandleEvent` (log "UISH---> DualDisplayStateEngine::HandleEvent()", `0x811603f`; default branch log at `0x811a0c4`) dispatches by a compare tree over 196 event ids plus one jump table (`0x8117e18`, events 448-454). Of 2800-2825 it handles **only 2813 (`EVT_SET_ROUTE_GUIDE`, navigation)**; 2803 and the `CONNECTED_CAR` events fall to the default branch **[disasm]**. No `cmp` against 2800-2812 exists anywhere in the binary.
- UISM's launch table (`strings`) has no projection binary (doc 13 §10.1). The only trace of mode 58 is the AV-mode → app table at `0x823d3b4` (used by `0x8159610`), where 58 maps to the same entry as the AVP media modes (app 28) **[disasm]**: a shared-header leftover, not a CarPlay path.
- Conclusion: no slot can be opened by sending CarPlay events; option D of doc 13 §10.2 is closed for this build.

### 3.3 Root-menu tiles that are always shown

How the home menu builds a view (`DHAVN_AppHomeScreen_InitData.cpp:615-660`) **[source]**: a row is added when its country mask matches and its `APP_DATA_AVAILABLE_*` flag (if any) is true; `APP_DATA_ENABLED_*` flags only grey it; `APP_DATA_INVALID` means "always there, always enabled". The North American root menu (`MENU_MODEL_MAIN_NA`, lines 271-296) is: **SiriusXM Data**, Phone, Bluelink (`APP_DATA_AVAILABLE_IBOX_MODEM`), Settings, Media (`ENABLED_MEDIA`), SiriusXM, FM/AM, Navigation.

| Tile | App / key | Gate in UISM | Verdict |
|---|---|---|---|
| **SiriusXM Data** (root, row 1) | `/app/bin/AppXMData`, app **25** (`APP_XM_DATA`), `EVT_KEY_SOFT_XM_DATA` = 136, entry 112 | `OnHandleXMDataKey` `0x80f9c74`: app 25 registered (virtual call with 0x19 at `0x80f9ceb`; popup otherwise), display valid, then launch `0x80f950c(display, 0x70)` **[disasm]**. No device, phone, Bluetooth or AV check | **Always shown, always enabled on a North American unit, independent of the phone** |
| E-Manual | `/app/bin/AppUserManual`, app 31, `EVT_INFO_E_MANUAL` = 178 | `OnHandleEManualKey` `0x80f98d0`: app 31 registered, display valid **[disasm]** | Two levels down (Settings), and greyed by `APP_DATA_ENABLED_HELP` (`InitData.cpp:465`), most likely while driving **[inferred]**. Worse than XM Data |
| Bluelink (root) | view, then iBox keys 400-435 → `AppIBox` (app 18) | tile needs `APP_DATA_AVAILABLE_IBOX_MODEM` **[source]** | With the iBox dead the tile is most likely hidden **[inferred]**; `AppIBox` is also the rescue team's tool (docs/28). Do not use |
| Pandora / Aha front USB, Pandora / Aha Bluetooth | apps 27 / 33 | §1, §3.1 | not usable for an iPhone during a session |

`AppXMData` is the SiriusXM Travel Link UI (weather, sports, stocks, fuel prices, movie times; class names in `strings app/bin/AppXMData`: `XMWeatherDataManager`, `XMAGWDataManager`, `NavigationDataReceiver`, `CXMSharedMemory`). The data broker is `dhxm` (`CXMDataMgr::TrafficEvt/WeatherEvt/getXMStock…`), a separate process that stays. All of it needs a SiriusXM data subscription. What the owner would lose: that UI, its weather-alert popups, and whatever it shares through `CXMSharedMemory` (consumer not identified) **[inferred from symbol names]**. `AppXMAudio` (satellite radio) has a key that jumps to SXM Data (`XMAudioEngine::HandleSXMDataKey`), which would then open our app.

Correction to the table: the check at `0x80f9ceb` is a virtual call on `[[engine+0x1638]+0x10]` with the app id (0x19 for XM Data, 0x1f for E-Manual). That it means "app registered/started" is **[inferred]** from it being generic over the app id and from the popup on failure; it is not a subscription check (it takes no XM state).

## 4. Relabelling the tile (question 4)

Label and icon are data, read at run time by `AppHomeMenu`; no binary changes.

- **Label.** `LocalizeTrigger` loads one `QTranslator` from `/app/share/AppHomeMenu/localization/DHAVN_AppHomeScreen_<lang>.qm` and translates the row's text id in context `main` (`DHAVN_AppHomeScreen_LocalizeTrigger.cpp`) **[source]**. Translations in the shipped files **[measured]**:

  | Text id | `en` | `es-na` | `fr-na` |
  |---|---|---|---|
  | `STR_HOME_XMDATA` | `SiriusXM Data` (13) | `Datos SiriusXM` (14) | `Données SiriusXM` (16) |
  | `STR_HOME_PANDORA_FRONT` | `Front Pandora` (13) | `Pandora frontal` (15) | `Pandora avant` (13) |
  | `STR_HOME_E_MANUAL` | `E-Manual` (8) | `Manual electrónico` | `Manuel électronique` |

  A Qt 4 `.qm` looks messages up by a hash of the source text, not of the translation, and carries no checksum. Each translation is a record `0x03, u32 byte length, UTF-16BE`. **`Apple CarPlay` is 13 characters, exactly the length of `SiriusXM Data` (and of `Front Pandora`)**, so the English label can be changed by overwriting 26 bytes in place (record at file offset 6829 in `_en.qm`); nothing else in the file moves. Other languages need either a same-length text (`CarPlay` padded with spaces) or a rebuilt `.qm` (Python writer, or `lrelease` on the Mac). The in-place patch is **[inferred]** safe from the format; check it renders in the emulator.
- **Icon.** Root tile `IMG_ICON_MAIN_XM_DATA_180` = `/app/share/images/AppHome/main/ico_home_180_sxmdata_{n,f,p}.png` (normal, focused, pressed; `InitData.cpp:201`) **[source]**. Replace three PNGs of the same size.
- **Factory hashes** (unpacked `DH.USA.SOP.10.031` rootfs; confirm with a `check` report from the car before adding to `carplay/install/known_versions.txt`):

  ```
  /app/bin/AppXMData                                            6fd88ebdf94caade1007dbca854700dd24cc2e86b78ec3705806bbcf0833a774  (14,022,203 bytes)
  /app/share/AppHomeMenu/localization/DHAVN_AppHomeScreen_en.qm   4062af82cba59bfa3d12265ad99a6ebeebcfa66fcc140a5e9da644104751bd60
  /app/share/AppHomeMenu/localization/DHAVN_AppHomeScreen_es-na.qm a9702b4cb3002389b7321442c42b980afb736a1bbe25a828deaddf9930a7309d
  /app/share/AppHomeMenu/localization/DHAVN_AppHomeScreen_fr-na.qm c8ed077f3fef2066a98a5d4ec8a821ab5b4fb2df04ef87cfcdfbb3e5db3a0ec5
  /app/share/images/AppHome/main/ico_home_180_sxmdata_n.png       871d28a84ad9fe7094fee3202c2e760b44548b8da4b04451af4fe640ec51032c
  /app/share/images/AppHome/main/ico_home_180_sxmdata_f.png       e2f0e332d38dc31644c310db142625488d7e10ad532d5962f24d49e6b808484e
  /app/share/images/AppHome/main/ico_home_180_sxmdata_p.png       969aa5e014f3b06984b1347e84161b35696476c5a7de67162bd128653d48409a
  ```

- **Zero-patch variant.** Replace only `/app/bin/AppXMData` and leave label and icon alone: the tile still reads "SiriusXM Data". The replacement is a whole file swapped by the existing hash-checked installer, not a patch of a factory binary. Relabelling can follow as a separate, independently restorable step.
- No approach gets a tile without replacing *some* app file: UISM launches apps only from its fixed path table, and a process that takes `com.lge.car.afw.app25` while the factory `AppXMData` also runs would fight it for the name **[inferred]**.

## 5. Damage and reversibility (question 5)

| Slot | User loses | Survives role switch | Reversible with our installer |
|---|---|---|---|
| **SiriusXM Data (app 25)** | SiriusXM Travel Link screens and their weather alerts (needs a paid data subscription; owner's status unknown). Satellite radio, navigation and `dhxm` untouched | yes: no device gate | yes: one more `FACTORY` line; optional `.qm` and three PNGs, each its own line |
| Pandora (app 27) | Pandora over USB/Bluetooth | **no** (§1.1) | yes (already built, doc 13 §10.5) |
| Aha (app 33) | Aha | iPhone: no gate passes at all (§3.1) | yes |
| E-Manual (app 31) | on-screen owner's manual | yes, but greyed while driving | yes |
| Bluelink / `AppIBox` (app 18) | iBox screens; conflicts with the iBox rescue (docs/28) | n/a | yes, but do not |

## 6. Audio and AV mode: what the slot choice does not solve

XM Data is a non-AV app: bringing it to the front does not change the AV source, so the radio keeps playing under the CarPlay picture **[inferred from the launch path, which passes no AV mode]**. Every AV identity reachable by an iPhone during a session is lost at the role switch (§1.1). How CarPlay audio reaches the speakers (and how mute, calls and the volume knob behave) is a separate problem for the audio work; options to study there: writing PCM below UISM (doc 13 §10.2 B, unverified), or an AV mode whose availability does not depend on the phone (none found in this pass).

A related risk: when the phone leaves the bus while the AV mode is iPod audio (11), which the media player may select by itself when the iPhone is plugged in, `OnHandleIPodRemoved` calls `SetNextAvEntryPoint` (`0x80fc2a6`, log "> SetNextAvEntryPoint : [%1][%2]") or `0x8136196` **[disasm]**. Whether that pulls another app over ours is **[open]**; check on the car.

## 7. Recommendation

**Use the SiriusXM Data slot (app 25, `/app/bin/AppXMData`) for the CarPlay screen. Drop the Pandora slot for CarPlay.**

Why: it is the only slot found that is on the root menu, always shown and enabled on a North American unit, and gated by nothing that the role switch, Bluetooth or the iPhone can change (§3.3). The Pandora slot is gated on the factory iPod stack seeing the phone on the host port, and the role switch removes exactly that (§1.1). The Bluetooth slots are closed to an iPhone (§3.1). The native CarPlay events do nothing in this UISM (§3.2). The user loses only the SiriusXM Travel Link screens (§5).

What to build:

1. Re-target the placeholder `carplay/app/AppPandora` to app 25: own `com.lge.car.afw.app25`, `Registered(1, 25)`, answer `EVT_REQUEST_FG` with `EVT_RESPONSE_FG`, hide on `EVT_REQUEST_BG`, send `EVT_KEY_SOFT_HOME` on Back. Install as `/app/bin/AppXMData`.
2. Self-foreground: once the CarPlay session has video, send `Event(EVT_KEY_SOFT_XM_DATA=136, src 25, dst 1, cmd 0)` with a 20-byte `APP_EVENT_DATA_BASE_T` payload (`sIsJogEnabled` at offset 12) to UISM, like the home menu does (`DHAVN_AppHomeScreen_AppEngine.cpp:769-776`). The handler ignores the command and always uses entry 112 (`0x80f9d30`) **[disasm]**.
3. Installer: add `FACTORY /app/bin/AppXMData 6fd88ebd…` (after a car `check`), and, as a second optional step, the `en.qm` label patch (`SiriusXM Data` → `Apple CarPlay`, same length) and the three `ico_home_180_sxmdata_*.png`. Keep the Pandora slot restorable as it is; do not use it.
4. Leave Pandora, Aha and `AppIBox` alone: Aha's Bluetooth entry is the Android Auto slot (doc 14), `AppIBox` belongs to the rescue work.

Check in the emulator (instance 4, overlay with `gl-install`; no phone needed, which the Pandora slot never allowed):

- the load sequence still completes with the replacement registered as app 25 (`Launch XMDATA`, `Register XMDATA`);
- tapping the root SiriusXM Data tile brings it to the front (`OnHandleXMDataKey`, `EVT_REQUEST_FG` to app 25), and Home/Back returns;
- **the app's own event 136 is accepted** (the open point of §2);
- the `en.qm` in-place patch renders "Apple CarPlay" and nothing else in the home menu changes;
- `install` → reboot → `restore` → hashes back, as in doc 13 §10.5.

Check on the car:

- `check` report: hashes of `AppXMData`, the three `.qm` and the PNGs on `DH.USA.SOP.10.031`;
- the tile is present and opens our app with no phone, with an iPhone plugged in, and **during a CarPlay session after the role switch**;
- what UISM does on `EVT_IPOD_REMOVED` when the AV source is iPod audio vs FM (does anything cover our window?); collect UISM's log lines ("OnHandleIPodRemoved", "SetNextAvEntryPoint") from `log.log`;
- `restore` on the car.

## 8. Open questions

1. Does `HandleEvent` filter `EVT_KEY_SOFT_XM_DATA` by source before `OnHandleXMDataKey`? (emulator, first)
2. Meaning of `[engine+0x13b0] == 7` (vetoes the Pandora and Bluetooth checks) and of `0x81597fa`. Not needed for the XM Data slot.
3. Who reads `AppXMData`'s `CXMSharedMemory`, and does navigation lose anything (fuel prices, weather on the map) without it? Compare with and without the replacement on the car if the owner has an SXM data subscription; ask the owner whether they do.
4. CarPlay audio path and AV mode (§6), including mute on calls and volume.
5. Does the media player switch the AV source to iPod audio by itself when the iPhone is plugged in before the role switch, and what does `SetNextAvEntryPoint` then do on removal?
6. Language: if the owner uses `es-na` or `fr-na`, the label needs a rebuilt `.qm` (no same-length text fits nicely).

## 9. Dead-app slots beyond SiriusXM Data (2026-11-25)

Question from the owner: "are there other candidates besides SiriusXM Data? There are more dead apps." Scope: every app in UISM's launch table (`strings app/bin/UIStateManagerDaemon | grep ^/app/bin/`) that does nothing useful on this car (North America, iBox dead). The hope was an **AV app** slot: UISM would then switch the audio source to us, mute us for calls and give us the volume knob (§6), which the non-AV XM Data slot cannot do.

Method: app ids from `DHAVN_AppFramework_Def.h:170-207` **[source]**. Which soft-key events `DualDisplayStateEngine::HandleEvent` dispatches: every `cmp eax, imm` between `0x8115f00` and `0x811a300` (205 distinct ids) **[disasm]**. The **per-app country gate** `0x81594e0` (called through `0x81595be(P, app, display)` before a launch; failure shows a popup): a jump table at `0x823d320` indexed by app id, read from `.rodata` **[disasm]**. The country variant is `[engine+0x1674]`; this car is 1 (North America, §1 item 3). Script: capstone + pyelftools over the shipped binary (session scratch, not kept).

| App (id) | Binary | Soft key → handler | Country gate (`0x823d320`) | Verdict |
|---|---|---|---|---|
| Mobile TV / DMB (10) | `AppMobileTv` | `EVT_KEY_SOFT_MOBILETV` 67 → `OnHandleDMBKey` `0x8105380` (gate call `0x81053f7`, app 0xa) | **country 0 only** (`0x8159517`) | closed on a US unit: the gate fails and UISM shows the popup. It is the closest factory analogue to CarPlay (video + AV mode), but unreachable |
| DAB radio (26) | `AppDAB` | `EVT_KEY_SOFT_DAB` 121 → `0x810503c`; `EVT_KEY_SOFT_DAB_RADIO` 193 → `0x81074f8` (gate call `0x8105166`, app 26) | **country 5 or 7 only** (`0x8159579`) | closed on a US unit |
| MirrorLink (32) | none shipped | `EVT_SOFT_KEY_MIRROR_LINK` 1100 is **not** dispatched (no compare for 1100–1102, 1105–1107; 1103/1104 are compared, Bluetooth status) | **never** (`0x8159595`) | dead in this build, like the CarPlay events (§3.2), even though `EVT_ML_AUDIO_REQUEST/START/STOP` exist in the header |
| Interactive guide (34) | none | `EVT_INFO_INTERACTIVE_GUIDE` 177 → `0x811a255`: `mov esi,1; jmp` (a no-op) | **never** | dead |
| Info (9) | `AppInfo` | — | any country (`0x8159501`) | **live, do not use**: it is the HVAC / NonAV info screen (`NonAV_Engine::activateHvac`, `NonAVMain.qml`), shown when the climate controls change |
| Camera (20) | `AppCamera` | — | any country | **never**: the rear camera |
| E-Manual (31) | `AppUserManual` | `EVT_INFO_E_MANUAL` 178 → `OnHandleEManualKey` `0x80f98d0` | any country | possible, but two levels down (Settings) and greyed by `APP_DATA_ENABLED_HELP` (§3.3). Worse than XM Data |
| Media autotest (35) | `AppMPAutoTest` | started by the engineering menu (`AppEngineering`: `processAutoTest`, `/app/data/AppEngineeringMode/autotest.conf`); UISM has `killall -9 AppMPAutoTest` | any country | **lead, unverified**: a factory test app that asks UISM for AV mode changes (`MPAUTOTEST:EVT_MP_MODE_CHANGE_REQ:ucAvModeState[%1]`, handler around `0x80adcff`, branches on mode 7, 5, …). Worth reading for the CarPlay **audio** problem (§6): it may show how a non-media app gets an AV mode. It is not a user-visible slot |
| SiriusXM Data (25) | `AppXMData` | `EVT_KEY_SOFT_XM_DATA` 136 | country 1 or 6 (`0x815955d`) | **still the recommendation** (§7) |
| Pandora (27), Aha (33) | | | country 1 only | as before: Pandora dies at the role switch (§1.1); Aha is the Android Auto slot (doc 14) |
| iBox (18) | `AppIBox` | Bluelink keys 400–435 | any country | iBox is dead, but `AppIBox` belongs to the rescue work (docs/28) |

**Answer:** yes, there are more dead apps, but UISM's own per-app country table closes the two AV ones (DMB: Korea only; DAB: region 5/7 only), and MirrorLink / interactive guide are compiled out (gate "never", key not dispatched). Changing the head unit's country variant to open them would change far more than one slot. **The XM Data tile stays the slot for the CarPlay screen.** Audio arbitration remains open (§6); the new lead is `AppMPAutoTest`'s AV-mode request path (next: read that handler fully, then try `EVT_MP_MODE_CHANGE_REQ` from a stand-in in the emulator).
