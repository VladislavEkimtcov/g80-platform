# 45. What we can put on the instrument cluster (2026-12-06)

Starting point: `docs/41_instrument_cluster_facts.md` (the wire facts) and `docs/42` (the capture plan).
This document adds what the factory software sends to the cluster **for each source**. It ranks what the
retromod could add, with how to do each and what must be measured first. Navigation content (turn arrows,
road names, speed limits) belongs to the HUD/navigation work (`docs/39`, `docs/40`, `docs/43`, `docs/44`) and is
only listed in §4 as a pointer.

Evidence tags as in doc 36: **[source]** = shipped debug source under
`$R/usr/src/debug` (`$R` = `~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs`), **[strings]** =
`strings` on `$R/app/bin/*`, **[car]** = car log. Paths below are relative to `$R/usr/src/debug`. `MP` =
`DHAVN_AppMediaPlayer/src/util/DHAVN_AppMediaPlayer_Notifier.cpp`.

---

## 1. New facts: what the cluster is given today

### 1.1 Text is one line per source, at most 32 characters

* Every media app sends **one string** per source on its CAN-TP id (doc 41 §4). The iBox's cluster API has
  the same model: each source class has one `sendFilename(mFilename)`
  (`AhaRadioCluster`, `UsbCluster`, `IpodCluster`, `BluetoothCluster`, ...) **[strings, `scratch/com.windriver.odex`]**.
  There is **no separate artist or album field** on either route.
* The media player caps the text at **0x40 bytes = 32 UTF-16 code units**. For the iPod/BT ids the length
  byte also counts the opcode, so the cap is 0x41. The comment calls it the "TP message 64 bytes limitation",
  added 2013-06-11 (`MP:1183-1260`) **[source]**. Pandora has no cap. Its length byte is a `quint8`
  (`nLength2 * 2 + 1`), which wraps for titles over 127 characters
  (`DHAVN_AppPandora/src/DHAVN_AppPandora_Notifier.cpp:191-250`) **[source]**. Whether the cluster shows
  more than 32 characters, scrolls or cuts is not known (§3, Q2).

### 1.2 What each source sends

| Source | TP id / opcode | 0x114 OpState | Text sent | Evidence |
| :--- | :--- | :--- | :--- | :--- |
| Bluetooth audio | `0x485` / `3` | `0x08`, **placeholders only** (`SendClusterData_OpStateOnly`: no play time, no track number) | **title only**; `STR_MEDIA_UNKNOWN` when the title is empty or "Unknown" | `MP:1009-1027` [source] |
| iPod (USB) | `0x48F` / `1` | `0x61` | title | `MP:868-876`, `:4546-4576` [source] |
| USB / Jukebox / CD | `0x490` / `0x4E2` / `0x48D` | per doc 41 §2 | title | `MP:45-74` [source] |
| Pandora | `0x48F` / `2` | `0x0D` | title | `DHAVN_AppPandora_Notifier.cpp:164-178` [source] |
| Aha | `0x48F` / `3` (`DHAVN_AppAhaBase.cpp:562-565`) | via `SendClusterData` | title on a track change, **artist** on `EVT_UPDATE_CLUSTER` (the factory code is inconsistent) | `AhaRadio/src/DHAVN_AppAhaBase.cpp:437`, `:1594` [source] |
| SiriusXM | `0x4B6`, **no opcode** (§1.2a) | `0x31` with the preset; `0x3B`/`0x3C`/`0x3D` = receiving / weak / lost (§1.2a) | **station name** only, plus channel number in frame `0x196` | §1.2a [disasm]; car: `excursion4/x4_20261121_200438/logs/log.log:790` (`Adv=STR_XMRADIO_LOSS_OF_SIGNAL`) |
| BT phone | not decoded | n/a | phone names (`ClusterTpName0`, `ClusterTpName1`, conference), caller via UISM | `AppBtPhone`, `UIStateManagerDaemon` [strings] |

### 1.2a SiriusXM, decoded from the binary

`AppXMAudio` has no shipped source, but it is not stripped and ships `AppXMAudio.map`.
`objdump -d` of `$R/app/bin/AppXMAudio` gives **[disasm]**:

| Function (address) | Sends |
| :--- | :--- |
| `onSendXMDataToClusterForStationName` (`0x80870a0`) | CAN-TP `04 B6 <len> <UTF-16LE name>`: TP id **`0x4B6`**, length = 2 × characters, **no opcode byte**. The name is the `QString` at `this+0x54`. The local buffer is 64 bytes and there is no length cap, so names are short by assumption. |
| `onSendXMDataToClusterForStationNameClear` (`0x8086fc0`) | CAN-TP `04 B6 02 00 00`. *The car sends `04 B6 00` (length 0, no text; `MMus` log 2026-11-21, doc 49 §3.3)* |
| `onSendXMDataToClusterForPresetNum` (`0x8057840`) | `0x114` = `B1 (E0\|preset) FF FF FF FF FF FF`: bit 7 set, OpState **`0x31`** = XM, tuner area all ones, preset 1-based (0 = not a preset), all other fields placeholders |
| `onSendXMDataToClusterForChNum` (`0x80578c0`) | own frame **`0x196`** = `FF FF FF (FC\|ch>>8) (ch&FF) FF FF FF`: 10-bit channel number |
| `…DRadioReceiving` / `…SignalWeak` / `…SignalLost` (`0x8057a30`/`a70`/`ab0`) | `0x114` = `BB` / `BC` / `BD` then seven `FF`: OpStates `0x3B`/`0x3C`/`0x3D` |

`onSendXMDataToCluster` (`0x80872a0`) calls preset, channel number, then station name, or one of the signal
states. **No function sends artist or song to the cluster**, although the app holds both
(`CXMChannelInfo::ArtistChanged`, log format `Name:%s, Artist:%s, Title:%s`) **[strings]**.
`0x196` is a fourth HU→cluster frame besides doc 39's set; doc 41 §8 saw only `0x197` in the emulator
because XM was not playing. Not yet known: how artist and song reach `AppXMAudio` from the `dhxm`
process (which owns the XM module UART `/dev/ttyAM2`). No D-Bus or file path was found in the strings. The
garage car logs have no song data (no signal). The OSD string it builds (`@OSD:F^SXM^INFO^SXM^…`, sent with
`OSDWriter::SendOSD`) holds the channel number and name; whether it also holds the song is not read yet.

The media player **has artist and album for Bluetooth and throws them away**. `onBTMusicInfoChanged(title,
album, artist, count)` stores all three in `m_devices[MEDIA_SOURCE_BLUETOOTH]` and sends only `m_title`
(`MP:1009-1027`). The HMC requirement quoted all over that file is "Cluster display = OSD display"
(`MP:299` ... `:4660`).

### 1.3 Where the Bluetooth track data comes from

`AppBtPhone` posts it to the media player as an app-framework event: `EVT_POST_EVENT` from `APP_BTPHONE`
(= 8, `DHAVN_AppFramework/hdr/DHAVN_AppFramework_Def.h:178`), command `EVT_BT_MUSIC_SET_INFO` (= 152, same
file `:603`). The payload is a `BTMUSIC_CURRENT_PLAY_INFO` with UTF-8 `cstrTitle`, `cstrArtist`, `cstrAlbumName`
and `iTrackNumber`, `iTotalTrackNumber` (`DHAVN_AppMediaPlayer/src/engine/DHAVN_AppMediaPlayer_EngineAudio.cpp:730-756`)
**[source]**. The struct's header is **not** shipped, so the field offsets are unknown (§3, Q5).
App-framework events travel over the session bus through UISM. This is the bus we already eavesdrop on
for GPS (`tools/gpscard/gpslisten.py`; rule: the filter must return HANDLED for method calls not addressed to
us, or libdbus answers the real caller with errors).

### 1.4 What comes back from the cluster and its bus

* `AppBtPhone` takes CAN-TP **from** the cluster: `LgeDBus_CANTPMicomRecv`, `LgeDBus_EventCANTPMicomSend`
  (micom event `0x8404`, doc 41 §9.3) **[strings]**. The cluster talks back about phone matters. The content
  is unknown.
* *Correction 2026-12-10 (doc 49 §2.3-2.4): `0x531` is `GW_DATC_P_05` (outside temperature); the drive mode is
  `CLU_CLU_HU_PE_01` = `0x1DF` byte 6, and the BT phone uses `0x485` opcodes 1/2 (doc 49 §3.3).*
* `AppInfo` reads `CLU_CLU_HU_PE_01` (`0x531`) `C_DrivingModeState` and logs `REQUEST FG, DrivingMode`: a
  drive-mode change brings AppInfo to the front **[strings]**. It also reads the climate frames
  `GW_DATC_P_05`, `GW_DATC_PE_02` to `PE_05` **[strings]**. Payload layouts are unknown.
* No other factory binary names an MM-CAN message (`AppCamera`: `HU_AVM_PE_00`; `AppNavi`: doc 39's set)
  **[strings]**.

### 1.5 What our code needs to send text

`LgeDBus_CANTPSendMsg(ay)` on the session bus, service `com.lge.car.micom`, path `/Dtc`, interface
`com.lge.car.micom.dtc` (`MP:1262-1278`). The firmware has no `dbus-send` (only `dbus-launch` and
`dbus-binding-tool` in `$R/usr/bin`). But our `AppXMData` shell already holds a libdbus session connection
(`apps/shell/shell_main.c:247-386`), so a sender costs a few lines there, or a small C tool built the same
way. Binary frames (`0x114`) need a raw `can0` socket as root, as `apps/carplay/cp_hud.py` already does.

---

## 2. What we could add, best first

### A. Title and artist for Bluetooth music: recommended first

The owner's daily audio path is Bluetooth (TODO.md: SiriusXM / Bluetooth / DVD; CarPlay audio is parked).
This works for every phone and does not need CarPlay running.

* **What the cluster would show:** one line, `Title · Artist`, cut to 32 characters. The title is kept whole
  where it fits, then as much artist as fits. The other option is to alternate title and artist every few
  seconds; Q4 decides.
* **How:** a sidecar, either in the shell or a small daemon started by the launcher, eavesdrops two things
  on the session bus:
  1. `EVT_BT_MUSIC_SET_INFO`, to keep title, artist and album (§1.3);
  2. the media player's own `LgeDBus_CANTPSendMsg` for TP `0x485`.
  Right after the factory sends a non-empty `0x485` text, the sidecar sends the combined text on `0x485`
  with opcode `3`, through the same `LgeDBus_CANTPSendMsg`.
* **Why it follows the factory's send:** the factory only sends when its own gates allow it: cluster update
  on, Bluetooth is the AV source, no call (`MP:1138`). Sending only after the factory has just sent
  copies all three gates without reading them. A factory clear (empty text) is never overridden, so calls
  and source changes behave as stock. The callers in `MP` send text on track, source and cluster-update events, not on a timer
  (§1.2 rows), so one follow-up send per factory send should hold. The car run confirms this (Q4).
* **Fail-safe:** if `com.lge.car.micom` is missing or the struct cannot be parsed, send nothing. The stock
  title stays.

### B. Now-playing from the iPhone while CarPlay runs

The identification already declares `StartNowPlayingUpdates` (`0x5000`) and `NowPlayingUpdate` (`0x5001`)
(`tools/excursion6/x6_carplay.py:96-97`), and nothing subscribes yet. A subscription next to the
route-guidance one (`docs/43` §2) would give title, artist, album, elapsed time and duration. The TP id
must be the one for the source the head unit currently plays, `0x485` while Bluetooth carries the sound.
This only matters while the CarPlay card runs, and while it runs the Bluetooth path (A) may already give
the same data. Build B only if A falls short. The `0x5001` parameter ids must be read from the same
sources doc 43 used (carplayd `spec.rs`); they are not checked here.

### C. Play time on the cluster for Bluetooth

For Bluetooth the factory sends `0x114` with all-ones placeholders, so the cluster has no play time for
Bluetooth (§1.2). A or B know the track position, B exactly and A from AVRCP if the struct carries it. We
could send `0x114` with OpState `0x08` and the real time once a second, using the doc 41 §2 layout. This
writes a binary frame that the factory also writes, so it needs the same "follow, never fight" rule as
doc 43's `0x115` relay. Do this after A works on the car.

### D. A short message line for our own apps

The same text line could carry a short note from a cartridge app for a few seconds, then put the title back.
Examples: "Last Gas" distance to the next station (`utilities/README.md` §7.6), a timer, or "Card ready".
This is opt-in per app, never while a call is active, and always restores the factory text. It depends on
Q3: whether the cluster shows a text whose TP id does not match the current source.

### E. Reading from the cluster bus

* **Drive mode** (`0x1DF` byte 6, doc 49 §2.4; not `0x531`) could theme the launcher or log the mode with trips. The payload is
  unknown. Capture it by switching modes once while `can0` is recorded (fits the doc 42 Phase B card).
* **Climate** (`GW_DATC_*`) is on the same bus and is also unknown.
* These are read-only and carry no risk to the car.

### F. More ideas (brainstorm 2026-12-06, ranked by how solid the ground is)

* **SiriusXM artist and song.** `AppXMAudio` holds both but sends only the station name, on TP `0x4B6`
  (§1.2a). The *sending* half is now known: follow its `0x4B6` send with `Song · Artist`. The open half is
  where our code can *read* the song: there is no D-Bus or file path found so far (§1.2a).
* **Favourite-artist and game alerts.** The same XM code raises "Artist/Song/Game Alert" on the main
  screen. Echoing it as a few seconds of cluster text is a variant of the item above.
* **Greeting at start-up.** A few seconds of text such as `Good morning` on the first factory send after
  boot, then the stock title. This is only safe as a follow-up send, as in A.
* **Timer or stopwatch in the play-time field.** `0x114` carries hours, minutes and seconds plus a 16-bit
  track number (doc 41 §2). If the cluster draws them for the current OpState, they could show a parking
  timer or a lap or question counter. Unknown until the car run shows what the cluster draws for each field.
* **Ticker or one-line game while parked.** Re-sending the text a few times a second scrolls a message, and
  the jog could drive a 32-character game. Allow it only when parked (doc 36). The CAN-TP send rate
  the micom path tolerates is unknown.
* **Compass.** This is already factory behaviour, not a new trick: with no route, AppNavi's `0x115` byte 3
  is a compass sector (doc 43 §4.1). Whether the cluster or HUD draws it is part of the nav agent's capture.

### Not possible or not wanted

* **Album art or any picture:** both routes are text only.
* **Changing the cluster itself:** there is no flash path from the DIS or the iBox (doc 41 §10.7).
* **Anything on C-CAN or the gauges:** never. We only use the routes the factory apps already use (CAN-TP
  text through micommanager, and `0x114` on MM-CAN).
* **Caller ID:** already done by the factory (UISM / `AppBtPhone`), and CarPlay calls also go over
  Bluetooth hands-free.

---

## 3. What must be known before building

| # | Question | Cheapest way to settle |
| :--- | :--- | :--- |
| Q1 | Does this car's cluster show the Bluetooth song title today? (`variant.AdvancedCluster`, doc 41 §7) | **Ask the owner**: they have seen it or not |
| Q2 | How many characters does the cluster show, does it scroll, which glyphs does it draw (`·`, `–`, accents)? | car, parked: send test strings, ask Yes/No |
| Q3 | Is a text shown when its TP id does not match the current OpState in `0x114`? **No** (car, drives up to 2026-12-27: `0x4E2` texts without the Jukebox state, the cluster stayed on the old input) | answered |
| Q4 | Does a second send right after the factory's replace it cleanly, without flicker? | car, same run |
| Q5 | Field offsets of `BTMUSIC_CURRENT_PLAY_INFO` | no car: disassemble `AppMediaPlayer` around the `EngineAudio.cpp:745-755` code (`QString::fromUtf8` on three pointers into the payload), then check against an eavesdropped event in the car run |
| Q6 | What `AppBtPhone` receives from the cluster (§1.4) | eavesdrop `LgeDBus_EventCANTPMicomSend` during the same car run |

**Order of work:**

1. Q1 (owner) and Q5 (disassembly).
2. Emulator: a guest-side sender sends `0x485` text through `LgeDBus_CANTPSendMsg`, and `micom_sim`'s
   `0189` decode (SHIMS M10) shows it arrived intact. Test the follow-after-factory logic by injecting the
   factory's call shape. Then do one unattended run (AGENTS.md).
3. One short parked car card in the doc 31 §5.9 style. Its steps: "Play music from your phone" (detected
   by the factory `0x485` send); the card sends about 5 test strings; after each it asks one Yes/No touch
   question, "Cluster shows ABC?" (12 s, default `no-answer`). It also switches drive mode once for E. That
   is one visit for Q2-Q4 and Q6, plus the `0x531` capture. It could share a visit with doc 42 Phase B.
