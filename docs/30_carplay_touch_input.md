# 30. CarPlay touch and jog input on the head unit

> **Status: 2026-11-24, research only (read-only).** Nothing here has been run on
> the car or in the emulator yet. Every fact is marked **[V]** (verified: read
> from firmware source, binaries or the disassembled kernel, with a reference),
> **[C]** (car-proven, from an earlier excursion) or **[I]** (inferred / not
> checked). Firmware paths are relative to
> `~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs/` unless they start
> with `boot/`.
>
> Scope: how a full-screen CarPlay app on the head unit gets touch (and
> secondarily the jog dial and hard keys), and how that maps to CarPlay. Video
> decode and the home-menu slot are covered by other work (docs/13 §10, §17).

---

## 1. The touchscreen, from the kernel up

### 1.1 Device

| Fact | Value | Evidence |
|---|---|---|
| Panel / controller | Atmel maXTouch behind the MICOM; the head unit never sees the controller, only MICOM SPI packets | docs/01 §2 **[V]** (firmware file name) |
| Kernel driver | built into the kernel, `micom_touchscreen_handle_event` / `micom_register_touchscreen` | `boot/System.map-…7.65-1.1` `c127240e`, `c1272788` **[V]** |
| evdev device | name **"LGE IVI MICOM Touchscreen"**, phys `lge/touchscreen0`, bus `0x1C` (SPI), vendor `0x016e`, product `0x0001`, version `0x0100` | disassembly of `micom_register_touchscreen` (strings at `0xc147904e`, `0xc1479068`) **[V]** |
| Node | `/dev/input/micom/touchscreen` (udev symlink), tag `micom_touchscreen` | `lib/udev/is_micom:8-10`, `lib/udev/rules.d/10-micom.rules:3` **[V]** |
| Permissions | `event*` nodes are `0660 root:video`; user `meego` is in group `video` → the app user can open it read-only | `lib/udev/rules.d/50-udev-default.rules:21`, `etc/group` (`video:x:39:meego`) **[V]** |
| Event types | **`EV_ABS` only** (+ implicit `EV_SYN`). **No `EV_KEY`/`BTN_TOUCH`, no `ABS_X`/`ABS_Y`** | `micom_register_touchscreen`: `evbit[0] |= 0x8` **[V]** |
| Axes | `ABS_MT_POSITION_X` 0…`ts_width`, `ABS_MT_POSITION_Y` 0…`ts_height`, `ABS_MT_TRACKING_ID` 0…65535 | `input_set_abs_params(dev, 0x35/0x36/0x39, …)` in the same function **[V]** |
| Multi-touch | **Protocol B, 5 slots** (`input_mt_create_slots(dev, 5)`), `ABS_MT_SLOT` emitted per contact | same function; handler loops over 5 contacts **[V]** |
| Range on the car | `ts_width` default 1280, `ts_height` default 720, **kernel command line sets `micom.ts_height=1440`** (the X screen is 1280×1440: front display = top half) | kernel data `0xc14f610c`/`0xc14f6110`; `boot/extlinux/*` `append … micom.ts_height=1440` **[V]** |

### 1.2 MICOM packet → evdev (from the disassembly of `micom_touchscreen_handle_event`)

**[V]** The handler gets 5 records of 5 bytes, one per contact:
`[state (1 = down)] [X hi] [X lo] [Y hi] [Y lo]` (big-endian 16-bit).

- `X += ts_horizontal_offset`, `Y += ts_vertical_offset`; both clamped to
  `ts_width` / `ts_height`. If the (writable) `micom.swap_flag` is set, `Y += 720`.
- A new contact gets the next `ABS_MT_TRACKING_ID`; only changed X/Y values are
  emitted; a lift emits `ABS_MT_TRACKING_ID = -1`; one `SYN_REPORT` per packet.
- Command `0x1111` is **touch clear** (the kernel side of
  `com.lge.car.micom /Dtc LgeDBus_TouchCleanup`, see §3.3). It releases every
  contact but one, moves that one to **(0, 0)** and releases it, and sets a flag.
  While the flag is set only that contact slot is reported, and its position is
  forced to (0, 0) until the finger lifts.
  → **A raw evdev reader must drop contacts at exactly (0, 0).** They are the
  cleanup sentinel, not a real touch (the top-left corner is under the status bar
  anyway).

### 1.3 Who moves the offsets

- `UIStateManagerDaemon` writes `/sys/module/micom/parameters/ts_vertical_offset`
  (`echo 720 >` / `echo 0 >`) when it swaps display content between front and rear
  ("SwapDC"). `libDualDisplayHelper` has the same code (`UpdateVerticalOffset`,
  `app/include/DualDisplayHelper/DHAVN_DualDisplayHelper.h:173-177`). Strings in
  `app/bin/UIStateManagerDaemon` **[V]**.
- So in normal use front touches arrive as Y 0…719; in swap mode as Y 720…1439
  (the rear half of the X screen). The app should **read
  `ts_vertical_offset` (or take `y mod 720`)** rather than assume 0. **[I]** that
  the G80 (no rear screen in the owner's car) ever enables swap.

## 2. How the touch reaches X and Qt

| Layer | What happens | Evidence |
|---|---|---|
| Xorg input | `InputClass "LG IVI MICOM Touchscreen"`, `MatchTag micom_touchscreen`, **`Driver "mtev"`**, no acceleration. Buttons: `evdev`, `CoreKeyboard`. Encoders: **`Ignore on`** (X never sees the jog) | `etc/X11/xorg.conf.d/90-micom.conf:1-22` **[V]** |
| `mtev.so` | MeeGo-era multitouch X driver on `libmtdev`; posts core pointer motion + button 1 for the first contact and XInput valuators per contact (labels `position_x`, `position_y`, `tracking_id`, `touch_major`…) | `usr/lib/xorg/modules/input/mtev.so` strings/imports (`xf86PostMotionEventP`, `xf86PostButtonEvent`, `mtdev_get`) **[V]** for imports; per-contact valuators **[I]** |
| Qt 4.8.3 | has the XInput2 multitouch path (`initializeMultitouch_sys`, `XISelectEvents`, looks for "Abs MT Position X/Y", "Abs MT Tracking ID") → `QTouchEvent` for widgets with `WA_AcceptTouchEvents` | `usr/lib/libQtGui.so.4.8.3` strings **[V]**; factory Photo viewer and User Manual use QML `PinchArea` (`app/share/AppMediaPlayer/qml/photo/DHAVN_AppPhoto_main.qml`) so 2-finger touch does reach Qt on the car **[I, strong]** |
| GTK 2 / PyGTK | core pointer only: one point, button 1 | car-proven with Durak, games/gtkgamecontrols.md §1 **[C]** |

### 2.1 Grabs and filters (does anything steal touches from the foreground app?)

- **`dhavn_wm` is not a window manager.** It selects only `SubstructureNotifyMask`
  on the root and, on every `MapNotify`/`ConfigureNotify`, raises its two OSD
  windows (`usr/src/debug/DHAVN_WM/src/dhavnwm.cpp:61-93`). No redirect, no
  grabs. **[V]**
- The OSD windows are 1280×93 at y = 0 (front) or y = 720 (rear), bypass-WM, and
  are raised over everything while shown
  (`DHAVN_WM/src/statusbar/osdview.cpp:31-54, 144-146`). **[V]** While an OSD
  (volume, media info, …) is on screen, taps in the **top 93 rows** go to it, not
  to us. **[I]** (an X window with no input shape gets the clicks in its area).
- **UISM grabs keys, never the pointer.** Its X imports are `XGrabKey`,
  `XGrabKeyboard`, `XUngrabKeyboard`, `XSelectInput`; no `XGrabPointer`/`XGrabButton`
  (`app/bin/UIStateManagerDaemon` dynamic symbols). **[V]** `dhavn_wm` and
  `micommanager_userspace` import no grab calls either. **[V]**
  (UISM's `XGrabKeyboard` explains the `GDK_GRAB_ALREADY_GRABBED` seen in
  games/gtkgamecontrols.md §2.)
- **App framework touch lock is in-process only.** `AppEngineBase::eventFilter`
  drops `MouseButtonPress/Release` and calls `SendTouchCleanUp()` when the app's own
  `m_bTouchLock` is set (`usr/src/debug/DHAVN_AppFramework/src/DHAVN_AppFramework_AppEngineBase.cpp:1168-1190`). **[V]**
  It filters events inside apps linked to the framework; it does not filter
  other clients.
- So **touch goes to whichever X window is on top at that point**, by plain X
  rules. A full-screen 1280×720 window at (0, 0), raised, gets every touch below
  the top 93 rows always, and in those rows too while no OSD is shown.

## 3. The DVD reference: how a factory app shows video and takes touch

### 3.1 Rendering

- DVD video is a **capture stream from the deck**: `GPlayerEngine` builds a
  pipeline `v4l2src device=/dev/video/dvd ! capsfilter ! <video sink>`
  (`LGE_Media_Controller/src/common/common.h:6` `DVD_DEVICE_PATH_FOR_PE`;
  `app/lib/libPlayerEngine.so.1.0.0` strings `pipelineDVD`, `v4l2src`,
  `DVD OR AUX sink handling`, `vaimagesink`, `MixVideoSink`, `qwidgetvideosink`). **[V]**
- The sink draws into a **separate native QWidget** (`QGst::Ui::VideoWidget`,
  `QGst::XOverlay::setWindowHandle(winId)`), `GPlayerEngine::m_pVideoWidget`
  (`deckmanager.cpp:385-395`). The app positions it in **X-screen coordinates**:
  full screen `SetVideoSizeWrtDisplay(0, 0, 1280, 720)`, 4:3 `(160, 0, 960, 720)`,
  title/disc-menu preview `(94, 210, 780, 435)`; on the rear display the same
  call adds 720 to y (`DHAVN_AppMediaPlayer/src/controller/video/DHAVN_AppMediaPlayer_Video_Controller.cpp:846-857`;
  `…/ScreenDVDPlayback.cpp:123-126`, `…/ScreenTitleDiscMenu.cpp:101-103`). **[V]**
- The QML UI is a `QDeclarativeView` with `WA_TranslucentBackground`,
  `WA_OpaquePaintEvent` and `background:transparent`
  (`DHAVN_AppMediaPlayer/src/DHAVN_AppMediaPlayer_Main.cpp:276-281`); the X driver
  is EMGD with a video overlay plane (`etc/X11/xorg.conf.d/xorg.conf:33-41`:
  `VideoKey 0x00990099`, `OverlayNoClip`, `UserOverlayControl`,
  `V4l2Buffering`). **[V]** for the settings. How the plane and the transparent
  UI are stacked is **[I]** (left to the video-decode work).

### 3.2 Touch on the DVD screen

- **Touch on the video is plain Qt mouse input on the QML layer**, not anything
  special: a full-area `MouseArea` on the playback screen calls
  `controller.onMouseClicked(true)` (show/hide the OSD controls); flicks change
  track (`app/share/AppMediaPlayer/qml/video/DHAVN_VP_Screen_Playback.qml:156-172`). **[V]**
- **DVD disc menus are driven by cursor keys, not by touch coordinates.** The
  title/disc-menu screen has on-screen arrow buttons and the jog, both ending in
  `controller.cursorKey(0..3)` / `select()` → `DVDManager::CursorKey`
  (`qml/video/screen_dvd/DHAVN_VP_DVD_TitleDiscMenu.qml:153-179`,
  `DHAVN_AppMediaPlayer/src/ui/video/screen_controllers/DHAVN_AppMediaPlayer_Video_ScreenTitleDiscMenu.cpp:298-313`). **[V]**
- The deck protocol *has* a direct-touch command (`Packet::DirectTouch(select, x, y)`,
  opcode `0x6C`, `LGE_Media_Controller/src/devicemanager/packet.cpp:872-886`; status
  `0x8D` `DS_CODE_DIRECT_TOUCH`), but **nothing calls it**. **[V]** So the DVD app
  is *not* a precedent for "touch at video coordinates → external device"; the
  iBox screen (touch → MOST `KeyInputStatus`, SHIMS H12) is the only factory one.

**Lesson for CarPlay:** copy the DVD pattern for *display* (video in its own
surface, an input-catching window on top that the app controls), but we must map
touch coordinates ourselves.

### 3.3 Touch cleanup

Factory apps call `com.lge.car.micom` `/Dtc` `com.lge.car.micom.dtc.LgeDBus_TouchCleanup`
on foreground/background changes and when touch-locked
(`DHAVN_AppFramework_AppEngineBase.cpp:1926-1940`;
`micommanager_userspace/src/objects/dtc.cpp:32-35` → `CMD_TOUCH_CLEANUP`). **[V]**
The kernel then produces the (0, 0) sequence of §1.2. Our app gets a release on
X like any other app; a raw evdev reader must handle the sentinel.

## 4. Jog dial and hard keys

### 4.1 Raw paths (what a non-framework program sees)

| Input | Path | Evidence |
|---|---|---|
| CCP jog rotation, HU tune knob, RRC dial | evdev `/dev/input/micom/rotary_encoders` (`016e:0003`), `EV_REL`, code 0 = HU, 1 = CCP, 2 = RRC, value = signed detents. **Xorg ignores it**; UISM's `JogDialListener` reads it (no grab) | `90-micom.conf:18-22`, UISM strings `JogDialListener::EVT_KEY_CCP_JOG_DIAL_ENCODER` **[V]**; spin car-proven in Durak **[C]** |
| CCP tilts ×8, centre push, Back/Home/Menu, faceplate and steering-wheel keys | evdev `micom_buttons` (`016e:0002`) → Xorg `evdev` as core keyboard → X keysyms; UISM holds passive `XGrabKey` grabs on 79 keysyms and also uses `XGrabKeyboard` | `90-micom.conf:10-16`, UISM imports **[V]**; tilts dead / push leaks for a popup over the update screen **[C]** (games/gtkgamecontrols.md §1–2) |

### 4.2 Framework path (what the foreground app in a UISM slot gets)

UISM turns every hard key into an `Event` and sends it to the **foreground app**
over the session D-Bus (`ReceiveEvent((iiiiay), i)` on `com.lge.car.afw.app<id>`,
docs/13 §10.3). This is how factory apps get the jog; it is the route the CarPlay
app should use once it owns the Pandora slot.

| Event | Id | Payload | Evidence |
|---|---|---|---|
| `EVT_KEY_CCP_JOG_DIAL_ENCODER` | 104 | **command field = signed detent count** (>0 right/CW, <0 left) | `DHAVN_AppFramework/src/DHAVN_AppFramework_AppEngineQML.cpp:506-519` **[V]**; id from the enum `DHAVN_AppFramework/hdr/DHAVN_AppFramework_Def.h:228-1392` (computed) **[V]**, matches `emulator/shim/g80-jogd:9-11` (DWARF) |
| `EVT_KEY_HU_JOG_DIAL_ENCODER` / `EVT_KEY_RRC_JOG_DIAL_ENCODER` | 103 / 105 | same | same |
| `EVT_KEY_CCP_JOG_DIAL_TOP_LEFT, LEFT, DOWN_LEFT, UP, CENTER, DOWN, TOP_RIGHT, RIGHT, DOWN_RIGHT` | 84–92 (`CENTER` = 88) | `KEY_EVENT_DATA_T { APP_EVENT_DATA_BASE_T header; KEY_STATUS_T keyStatus; }`, `keyStatus` 0 pressed, 1 released, 2 long, 3 critical, 4 cancel | `Def.h:1394-1401, 1444-1449`; dispatch `AppEngineQML.cpp:380-504` **[V]** |
| `EVT_KEY_CCP_BACK / HOME / MENU` | 81 / 82 / 83 | `keyStatus` | enum **[V]**; placeholder already handles Back 81 (`carplay/app/AppPandora:41`) |
| `EVT_KEY_SWRC_SEEK_NEXT / PREV`, `EVT_KEY_HU_SEEK_NEXT / PREV`, `EVT_KEY_CCP_SEEK_NEXT / PREV` | 58 / 59, 28 / 29, 437 / 438 | `keyStatus` | enum **[V]** |
| `EVT_KEY_SWRC_PTT` (voice) | 51 | `keyStatus` | enum **[V]** |

**[I]** Whether UISM actually forwards the tilts and the centre push to app 27
while it is in the foreground (rather than acting on them itself) is not proven;
factory Pandora's handler list (docs/13 §10.1) includes CCP keys, so it is
likely. **This can be checked in the emulator** (§7). If it holds, the "tilt dead /
push leaks" problem of the update-screen games does not apply to the CarPlay app.

## 5. The emulator's touch path (SHIMS R5, H6, H7, H12)

`g80emu web` / VNC → QMP `input-send-event` abs → QEMU `usb-tablet` on EHCI →
`/sbin/g80-jogd` grabs the tablet and re-emits the pointer as a uinput absolute
mouse "g80emu touch" (wheel → jog detents on the `016e:0003` uinput device) →
Xorg **`evdev`** driver (not `mtev`) → X core pointer
(`emulator/shim/g80-jogd:1-26`; SHIMS.md R5 and its fidelity gaps). **[V]**

Consequences:

- An app that takes touch **from X** behaves the same in the emulator and on the
  car (single point, button 1). Good for testing the whole CarPlay app except
  multi-touch.
- An app that reads **`/dev/input/micom/touchscreen`** finds nothing in the
  emulator: there is no `016e:0001` device.
- The web panel also sends every touch on its screen mirror as UDP JSON to
  `127.0.0.1:5277` (H12), used by the Android Auto bench. That is host-side and
  bypasses the guest, so it does **not** test the guest app's input path.
- Closing the gap (proposed, not done): let `g80-jogd` create a **uinput
  `016e:0001` device with the kernel driver's exact capabilities** (EV_ABS only,
  `ABS_MT_SLOT` 0–4, `ABS_MT_POSITION_X` 0–1280, `ABS_MT_POSITION_Y` 0–1440,
  `ABS_MT_TRACKING_ID` 0–65535, name "LGE IVI MICOM Touchscreen") instead of the
  absolute mouse. udev would then tag it `micom_touchscreen` and Xorg would load
  the factory **`mtev`** driver, removing an R5 fidelity gap. The 2.6.37 `uinput`
  does create MT slots (`uinput_write` calls `input_mt_create_slots` with
  `absmax[ABS_MT_SLOT] + 1`, kernel `0xc11e795c`) **[V]**. A two-finger mode in
  the web panel would be needed to drive it. Any such change needs a SHIMS.md row.

## 6. What CarPlay expects for input

### 6.1 Transport: HID reports over the event channel

- The accessory declares HID devices in **`GET /info` → `hidDevices`**, each with
  `uuid` (hex string), `name`, `displayUUID` (must equal the display's `uuid`),
  `hidProductID`, `hidVendorID`, `hidCountryCode` and a **`hidDescriptor`** blob.
  The display entry carries `features` and `primaryInputDevice`. Our receiver
  already declares a **touch screen (uuid "1")** and **media buttons (uuid "2")**
  and display `features 0x0A`, `primaryInputDevice 0`
  (`tools/excursion8/x8_receiver.py:259-296`). **[V]** (our code; iOS 26.5 accepted
  this `/info` and streamed video, docs/13 §17.6 **[C]**).
- Input is sent **from the car to the phone** as `POST /command` on the
  **encrypted event channel** (the connection the phone opens to our `eventPort`
  after `RECORD`, `Events-*` keys) with a binary-plist body
  **`{type: "hidSendReport", uuid: "<hex uid>", hidReport: <data>}`**,
  fire-and-forget. Source: `lvalen91/carplayd`
  `vendor/ncm_carplayd/receiver_core/crates/receiver/src/events.rs:227-240`,
  `hid.rs` header (Unlicense; the project says device-verified; it describes its
  layouts as clean-room re-implementations of Apple's C sources, so treat
  provenance with the docs/13 §9 caution). **[I]** for us until the car run.
  Our `Receiver.send_event()` (`x8_receiver.py:593-610`) already builds exactly
  this framing for `requestUI`; touch needs only a new plist type.
- No iAP2 HID component is needed for this path: our iAP2 identification
  (`tools/excursion6/x6_carplay.py:78-100`) declares none and carplayd's touch
  works the same way. **[V]** for our identification, **[I]** that it stays enough.

### 6.2 The touch report we already declared

Descriptor in `x8_receiver.py:260-267` (identical to carplayd's
`touchscreen_descriptor`): Digitizer / Touch Screen / Finger; 1 bit Touch + 7 bits
pad; X and Y 16-bit absolute, logical max patched to 1280 and 720 (bytes 39–40,
52–53). **No report id.** So each report is 5 bytes:

```
byte 0     bit 0 = finger down (1) / up (0)
byte 1-2   X, little-endian, 0..1280
byte 3-4   Y, little-endian, 0..720
```

A release repeats the last X/Y with bit 0 clear. **Single touch only.**

### 6.3 Multi-touch

iOS 26 added pinch/pan in CarPlay map apps *for vehicles with multitouch
displays* (press reports: [iDownloadBlog](https://www.idownloadblog.com/2025/06/13/apple-ios-26-carplay-multitouch-mapping-apps/),
[MacRumors](https://www.macrumors.com/2025/06/12/apple-highlights-two-smaller-carplay-changes/)).
How a head unit declares a multi-finger digitizer to CarPlay is **not public**;
carplayd's receiver is single-touch only and mentions a 12-byte multi-finger
report only as a reference. **[I]** Our panel and kernel can deliver it (5 slots,
§1.1), so this is a later experiment, not v1.

### 6.4 Knob (jog-driven CarPlay)

- CarPlay has a knob input mode (display feature "Knobs"; rotation, select,
  4-way nudge, Home/Back). Our `/info` already sets the display feature bits
  `0x0A`, which carplayd labels HighFidelityTouch | Knobs, **without any knob
  device** — that combination is proven to stream video. **[C]**
- **carplayd's incident (2026-07-06):** adding a third `hidDevices` entry (a
  from-scratch d-pad "knob" descriptor) made both the AirPlay and the iAP2 session
  fail to reconnect, with no error on either side; reverted. No public wire
  capture of a real knob device exists in that project. Source:
  carplayd `docs/18_HARDWARE_BUTTONS.md`, `info.rs:8-16`, `hid.rs` `knob` module.
  **Lesson: never ship a new HID declaration without an isolated test.**
- Media buttons (uuid 2, Consumer array: 0 release, 1 Play, 2 Pause, 3 Play/Pause,
  4 Next, 5 Previous; 1-byte report) are device-verified in carplayd for
  Play/Pause. **[I]** for us.

## 7. Recommended design

### 7.1 Touch, v1: take it from X, on our own full-screen window

1. The app's video surface is a **1280×720 window at (0, 0)** of the X screen
   (front display = top half), raised, like the DVD widget's full-screen
   geometry `(0, 0, 1280, 720)`. If the decoder draws into an overlay plane or a
   child window, put an **input-catching window on top** (an `InputOnly` X window
   or the app's own transparent top window), as the DVD screen's QML layer does.
2. Read **ButtonPress / MotionNotify (button 1 held) / ButtonRelease** on that
   window. Each becomes one `hidSendReport` to uuid "1":
   press → `[1, x, y]`, motion → `[1, x, y]` (coalesced to at most one report per
   ~16 ms), release → `[0, last x, last y]`.
3. Coordinate mapping: if the CarPlay picture fills 1280×720, X/Y pass through
   (clamp to 0…1280 / 0…720). If the picture is scaled or letterboxed (e.g. kept
   below the 93-px status bar), map `x' = (x − vx) · 1280 / vw`, same for y, and
   **drop presses that start outside the picture** (a drag that leaves it is
   clamped, as carplayd does).
4. Why X and not evdev for v1: X delivery already respects window stacking. When
   a factory popup, an OSD (top 93 rows), a call screen or another app covers us,
   the touch goes to it and **not to the phone**. Touch cleanup and touch lock
   arrive as ordinary releases. It is single-touch, which is all our declared
   descriptor supports, and it is car-proven (Durak) and identical in the
   emulator.
5. When the app goes to the background (`EVT_REQUEST_BG`) or loses its window,
   send a release for any finger still down, so the phone never sees a stuck
   touch.

### 7.2 Touch, v2 (optional): multi-touch from evdev, gated by X

- Open `/dev/input/micom/touchscreen` read-only, **never `EVIOCGRAB`** (that would
  starve Xorg's `mtev` and the whole HMI). Parse MT-B: `ABS_MT_SLOT`,
  `ABS_MT_TRACKING_ID` (−1 = lift), `ABS_MT_POSITION_X/Y`, `SYN_REPORT`.
- Subtract `ts_vertical_offset` (read `/sys/module/micom/parameters/ts_vertical_offset`)
  and drop contacts at exactly (0, 0) (touch-cleanup sentinel, §1.2).
- **Gate on X:** forward evdev contacts only while the X path says the primary
  finger is down on our window. This keeps the stacking safety of v1.
- Needs a multi-finger digitizer descriptor that iOS accepts. Unknown (§6.3);
  test as an isolated change.
- Alternative for a Qt/C++ app: Qt 4.8's XInput2 path delivers `QTouchEvent`s
  from `mtev` without touching evdev (§2), with stacking for free. **[I]** until
  tried.

### 7.3 Jog and hard keys

Take them from **UISM's framework events** (§4.2) in the Pandora slot, not from
raw devices:

| Car input | Event | CarPlay action (v1) |
|---|---|---|
| Steering-wheel / HU / CCP seek next, prev | 58/59, 28/29, 437/438 | media buttons HID uuid "2": Next (4) / Previous (5), then release (0) |
| CCP Back (81), HU Back (20) | — | leave CarPlay the factory way: `EVT_KEY_SOFT_HOME` (as the placeholder does). CarPlay's own Back needs the knob device |
| CCP Home (82), Map, Media, Phone… | handled by UISM | nothing; UISM switches apps and sends us `EVT_REQUEST_BG` |
| Jog rotation (104, command = detents) | — | **unmapped in v1.** Experiment: knob HID (§7.4) |
| Jog centre (88), tilts (84–92) | — | unmapped in v1; knob select / nudge later |
| Voice key (51) | — | `requestSiri` with `params: {siriAction: 1|2|3}` (iOS answered 400 without `params`) |

The raw `rotary_encoders` reader (Durak's `DialReader`) remains a fallback if
UISM does not forward rotation to app 27.

### 7.4 What to declare to the phone

- **Keep `/info` exactly as in excursion 8 v2** (touch uuid 1, media buttons uuid 2,
  display `features 0x0A`, `primaryInputDevice 0`, 1280×720). It is the only
  declaration proven with our phone.
- Add input as **new event-channel commands only**; no `/info` change is needed
  for v1 touch and media keys.
- Any new HID device (knob, multi-touch) is a **separate, single-change car
  test**, run after v1 works, following carplayd's incident lesson; if the
  session fails to come up, the card must fall back to the v2 `/info`.

## 8. Emulator vs car

| Test | Emulator (instance 5) | Car |
|---|---|---|
| App window gets X touches at the right coordinates, release on background | ✅ web panel / VNC touch → X core pointer | confirm |
| Touch → `hidSendReport` bytes (framing, encryption, uid, LE coordinates) | ✅ against the x8 self-test's simulated phone (extend it to decode `hidSendReport`) | — |
| iPhone acts on the touches (taps an icon) | ✗ (no phone in the guest path) | **needed** |
| OSD / popup over our window swallows touches | partly (OSD exists if `dhavn_wm` runs) | confirm |
| UISM forwards jog rotation, tilts, centre, Back to app 27 in the foreground | ✅ carpanel keys (`KP_*`) and wheel (g80-jogd) → UISM → our D-Bus `ReceiveEvent`; log the event ids | confirm (real `micom_buttons`) |
| Multi-touch evdev reader | ✗ today; possible after the §5 shim change | **needed** |
| `ts_vertical_offset` / swap behaviour | ✗ | check value once (read the sysfs file) |
| Media buttons → Next/Prev on the phone | ✗ | **needed** |
| Knob HID declaration | ✗ | isolated test card only |

## 9. Open questions

1. Does UISM send the CCP tilts / centre push / Back to app 27 when it is in the
   foreground, or act on some of them itself? (emulator first)
2. Does a 5-byte `hidSendReport` with our descriptor move the CarPlay UI on iOS
   26.5? (car; first input test)
3. Motion report rate the phone tolerates; whether coalescing to ~60 Hz is needed
   on the Atom's Python.
4. What `mtev` posts as core pointer when two fingers are down (first contact
   only, or centroid)? Matters for v1 if the user rests a second finger. (car or
   emulator after the shim change)
5. Multi-touch descriptor iOS accepts (§6.3); a real knob descriptor (§6.4).
6. Where the CarPlay picture sits: full 1280×720 over the status bar, or below
   it (then the mapping in §7.1 and possibly `viewAreas`). Decided with the
   video/slot work.
7. `ts_vertical_offset` on the owner's car at rest (expected 0).
8. Factory driving restriction (`EVT_DRS_SHOW` 600 / `EVT_DRS_HIDE` 601): factory
   video apps draw their own lock-out; CarPlay has its own driving restrictions,
   so the app probably should not block touch on DRS. Decide with the owner.

> **Car result (2026-11-25, docs/13 §19.4):** touch → `hidSendReport` worked on the car (drag accepted, 139 reports) until the phone stopped reading the event channel at ~113 s. Hard keys (MEDIA etc.) reach UISM and change the car's screens *behind* the card's topmost window, so a card has no exit. Every CarPlay card now needs an evdev Back/Home watcher and an exit not under the overlay (§19.4 requirements). Input (this doc) is the priority; audio is parked.

> **Excursion 15 (2026-11-26):** the card v2 spec and build, [docs/31](31_carplay_card_v2_spec.md): video area 1280×672 (the MIX sink's `WID`) and a separate 48 px exit strip below it that the overlay can never cover; touch maps window → phone as `y·720/672` (`VIDEO_MAP=scale`, or `crop`); presses in the strip never reach the phone; hard keys and jog are read from evdev (`/dev/input/micom/buttons`, `rotary_encoders`) and held with `EVIOCGRAB` while the session runs (§5.2, §5.4). The keys' evdev codes are still unmeasured; the card learns them (§5.9).
