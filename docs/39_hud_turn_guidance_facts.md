# 39. Head-Up Display Turn-Guidance Path — Statement of Fact (2026-12-05)

This document records, as established fact, how turn-by-turn guidance reaches
the projection HUD and LCD instrument cluster on the 2017 G80 (9.2" DIS,
`DH17MY.USA.SOP.210318.001`). It deliberately contains only what the system
*does*, not how this was learned; for open questions and the work needed to
close them, see `docs/40_hud_turn_guidance_excursion.md`.

---

## 1. The HU feeds the HUD without the iBox

The vehicle's map navigation is `AppNavi`, an application resident on the
factory navigation SD card in the dash slot (block device `/dev/mmcblk0p1`,
mounted at `/navi`). `AppNavi` relays turn-by-turn guidance to the
instrument cluster and projection HUD **entirely on its own**:

```
AppNavi  →  NaviCanClusterComm  →  DHAVN_QCANController
          →  Linux SocketCAN can0 (MM-CAN, 1 Mbps)
          →  MICOM MCU SPI bridge  →  MM-CAN bus
          →  Cluster (B2955) / HUD (B2956)
```

* The iBox is **not** in this chain. It is merely another node on MM-CAN. The
  iBox's `com.hkmc.cluster.*` API (`NavigationCluster`, etc.) is a *parallel*
  way for Android-side software to reach the same displays — not a dependency
  of the built-in navigation.
* The MOST ring is not involved either.

Consequence: **map guidance keeps steering the HUD even while the iBox is
stuck in flash mode.** This is by design, not by accident.

## 2. The HU→cluster/HUD message set

`AppNavi` emits the following frames on `can0`:

| Message | CAN ID | DLC | Content |
| :--- | :--- | :--- | :--- |
| `HU_CLU_PE_02` | `0x115` | ≤8 | Not decoded; logged as 8 fields |
| `HU_CLU_PE_07` | `0x123` | ≤8 | Not decoded; logged as 4 fields |
| `HU_CLU_PE_11` | `0x1E5` | ≤8 | Not decoded; logged as 5 fields |
| `HU_CLU_P_00` | `0x506` | ≤8 | Not decoded; logged as 8 fields |

Exact DLCs are not established (`SQCanFrame` carries at most 8 payload
bytes); the log strings print decoded field values, not raw bytes.

Two text messages are logged by the same code: `Cross Name(0xF0)`
(crossing-street name) and `Dest Info(0xF4)` (destination info). `AppNavi`'s
binary carries the micom CAN-TP D-Bus route (`LgeDBus_CANTPSendMsg` on
`com.lge.car.micom` `/Dtc`) and no other text transport, so these travel as
CAN-TP text messages — the same route the media apps use for track/artist
text — not as frames of the SocketCAN set above.

The cluster also talks back: `AppNavi` listens for CAN ID `0x5D7`
(cluster→HU feedback; also observed live in an excursion-13 log as decimal
`1495`).

These frames are separate from the media apps' cluster traffic: the 8-byte
binary media-state frame `0x114` is sent through the same
`DHAVN_QCANController` route by `DHAVN_AppPandora`, `DHAVN_AppMediaPlayer`,
`AhaRadio`, and `AppDAB` (`DHAVN_AppIBox` is not a `0x114` sender; it sends
its own `HU_CLU_PE_09`, `0x1E3`, 8 bytes). Track/artist *text* uses the
CAN-TP route above (media TP ID `0x48F`). Navigation's binary frames use the
direct SocketCAN set above.

## 3. Feature gating

Cluster/HUD guidance output is only active on vehicles with the relevant
options, gated by the engineering-menu variants:

* `variant.AdvancedCluster` — navigation prompts routed to the instrument
  cluster LCD (see `docs/15_engineering_menu_reference.md`).
* `variant.hud` — navigation and safety data output to the Head-Up Display.

## 4. What is *not* yet known

Recorded here so nobody mistakes the table above for a complete wire spec:

1. The **internal byte layouts** of `0x115`, `0x123`, `0x1E5`, `0x506` — and
   their exact DLCs — are not decoded; no field (turn type, distance, or
   otherwise) is identified.
2. The **`0xF0`/`0xF4` text messages** (payload encoding, sequencing,
   addressing) are not decoded. No `0xF1` exists in `AppNavi`.
3. The **periodicity of `0x506`** and the semantics of the `0x5D7` feedback
   are not characterized.
4. No capture of the outgoing frames has yet been taken, in the car or in the
   emulator, to confirm timing and payload behavior on the wire (the only
   live observation so far is the single `0x5D7` reception in excursion 13).

Closing these gaps is the subject of `docs/40_hud_turn_guidance_excursion.md`.
