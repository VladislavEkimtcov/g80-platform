# 64. Can our software get the radio's sound? Can the video chip encode?

Desk study, 2026-12-29. **[S]** factory source or header, **[C]** seen in the unit's binaries, **[M]** measured on a car, **[I]** inferred. The sound
inputs and outputs were tried on a car on 2026-12-29 (section 2); the encoder was not.

## 1. FM, AM and SiriusXM do not pass the processor

* **The tuners end in the audio chip beside MICOM.** MICOM's firmware has the tasks `TASK_RADIO` and `TASK_DIRANA_INIT` [C]: DiRaNA is NXP's family of car radio and sound
  processors. Which model, and how it is wired, is not known.
* **The factory's list of sources says the same** (`DHAVN_QRPMClient.h`) [S]: what the processor or the disc deck plays (USB, iPod, disc, Jukebox) exists as an `I2S` and an `SPDIF` source. FM
  (`0x10`), AM (`0x12`), SiriusXM (`0xB0`) and Bluetooth music (`0x70`) have no such pair: they reach the audio chip by themselves [I].
* **The amplifier gets one main channel for all of them.** MICOM asks for one `SPDIF` and two mono channels on the MOST ring once per boot, and not again when the source changes
  between FM, SiriusXM and our `0x61` [M]. So the choice is made before the ring, by MICOM.
* No factory program records a radio source. SiriusXM's instant replay and its "REC" channels are in the receiver module (section 4) [C].

## 2. The processor's sound inputs

| Input | What is known |
|---|---|
| `hw:0,1` capture (S/PDIF) | the disc deck: its status word says DVD (`AES1=0x19`) [M]; UISM can loop it to the output. Only zeros with FM and SiriusXM [M] |
| `hw:0,0` capture (analog) | does not open [M]; the codec's own pin table marks every analog input "not connected" [M] |
| `hw:1,0,3` left | the cabin microphone, only while a mixed channel is open [M]; right is silent |
| `hw:1,0,2` | the phone app and Settings **play** the ring tone there [C]; its input: only zeros [M] |
| `hw:1,0,0`, `,1`, `,4`, `,5` | only zeros [M] |

The kernel's name `radio-i2s-in` is no hint: the driver uses it for every one of these inputs [C].

**What the driver accepts** (kernel 7.65, `snd_card_ml7213i2s_capture`, `_playback`) [C]: only `S16_LE`; substreams 0 and 2 only 11.025, 22.05 and 44.1 kHz; 1, 4 and 5 only 16, 32 and
48 kHz; 3 only 16 kHz. Record in stereo: mono reads garbage on the microphone input [M]. The unit is the I2S master on all six, so a recording that runs is no proof that something is
connected. The first open of a substream after a boot also writes a codec's registers over I2C (bus 1, address 0x1A), with a table that depends on the rate; the factory's apps cause this
at 16 kHz and in the 44.1 kHz family. To add no new kind of write, open 1, 4 and 5 at 16 kHz once before 48 kHz: the driver does it only once per boot.

**Result, measured on a car: no input carries the radio.** Every input was recorded for 3 s with FM, with SiriusXM and with silence. All but the microphone gave only zeros, and the microphone was the same each
time. So there is no way to the radio's sound as the car sets things up; only a route inside MICOM's sound chip that somebody would have to switch on first is not excluded [I]. In the emulator such a recording
hangs its program until a restart, so a program must not wait for it.

**Leave the clock alone for playing** [M, 2026-12-30]: after `_IO('t', 27)` two seconds on `hw:1,0,2` took 5.6 s, and 0, 1, 4 and 5 stood still. What follows was the earlier guess, now refuted for the outputs
(for the microphone it was not tried again). Without `_IO('t', 27)` on `/dev/gpio_ctl` (12.288 MHz, as `AppVR` does it) the rates were wrong [M]: the microphone ran at about 44.1 kHz instead of 16, substreams 1, 4 and 5 at about
44.1 instead of 48, substream 0 at about 22 instead of 44.1. That the missing clock is the cause is inferred.

**The outputs:** with tones on `hw:1,0,0`, `1`, `2`, `4` and `5` together and nothing on `hw:0,1`, a person heard them with the sources `0x60`, `0x30` and `0x40` (the I2S twins of Jukebox, USB and iPod), and not
with `0x61`. One at a time (2026-12-30): **`hw:1,0,2` reaches the speakers** with each of the three. 0, 1, 4 and 5 were not heard,
but they had no running clock then, so they are not decided.

## 3. The video chip can encode, by all signs

* The kernel in use (7.65) has the encoder's driver (`topaz_*_tnc`) and its firmware for H.264, MPEG-4 and H.263 built in; `emgd_drv_video.so` has the matching code
  (`tnc_h264es.c` ...) and asks an encoder table for its entry points; `libgstmixvideoplugin.so` has GStreamer encoders for the three formats, and `/usr/bin/h264encode` is a test
  program [C]. Intel names hardware encoding of H.264 and MPEG-4 as a feature of the Atom E6xx.
* **Never run on a car by us.** Size, speed and whether it works beside decoding are open. The emulator has no such chip.
* The encoder does video only: no use for AC-3 or an upmixer.
* **The decoder can compute, but not usefully here.** H.264's weighted prediction adds scaled, shifted blocks, so a stream made for it multiplies matrices; two stock decoders on a Mac gave
  the predicted samples (2026-12-30). Every sum of two is rounded to 8 bits (24 to 30 dB of precision), the processor has to write the stream, and a network of only 26,000 weights
  at sound speed would need about 550,000 macroblocks/s, against 245,000 for 1080p30, the chip's rated maximum (calculated). The processor's SSSE3 does the same sums in about
  1 % of one hardware thread (calculated). CarPlay's picture needs the decoder too.

## 4. SiriusXM instant replay and the "REC" button

Desk study, 2026-12-30: `dhxm` (it still has its debug information), `AppXMAudio` and its QML. Not timed on a car.

**The recording is in the receiver module, not in the head unit.** `dhxm` controls the module over `/dev/ttyAM2` with SiriusXM's SXi protocol. It sends commands and gets status and song titles back. None of its
commands asks for sound, and its "audio connection" is an empty structure [C]. The module's setup has an `un8I2SControl` field, so the sound leaves on an I2S line, to the audio chip [I]. So there is no file, and no way for our software to save or export a recording.

There are two kinds of buffer:

| | Channel you listen to | "REC" channels |
|---|---|---|
| Name in the code | instant replay (`IRPlaybackControl`) | Smart Favorites (`ChanAttrList`) |
| Started by | tuning to the channel | **REC** beside a preset in the channel list; at most 6 (`AddSmartFavoriteItem`) [C] |
| Kept when you tune away | no: the module is set to "delete on tune" [C] | yes, that is their purpose [I] |
| On tuning in | starts live | also starts live: `dhxm` asks for play point 0 (`LIVE`), not `START` or `AUTOMATIC` [C]; rewind to hear what was recorded [I] |

* **Commands** (first 16 bits) [C]: `0x0402` replay control, `0x0284` the list of REC channels (list type 1), `0x0283` play point, `0x0020` module setup. `0x0402` carries a code, a signed 16-bit offset and a 16-bit song id. The codes:
  1 live, 2 play, 3 pause, 4 / 5 next / previous song, 6 oldest point, 7 a song, 8 a time offset; 9 to 13 are 4 to 8 again, but they play on instead of staying paused. The factory's **Live** button is a time offset of the largest value, not code 1.
* **Songs** are marks in the buffer. By default the module is set to start a new one when the title text changes, not on the program id [C].
* **Length:** the module reports the size of its buffer itself, `dhxm` has no fixed value [C]. The factory's text says 60 minutes; the size on a car was not read. Whether a REC channel gets as much is not known.
* **The "limit is 60 minutes" window never appears:** `AppXMAudio` only logs the warning, and nothing in it raises the signal that opens the window [C].
* **REC channels are remembered, their sound is not known to be:** the channel numbers are in `/app/data/AppXMAudio/SmartFavorite` and are sent to the module again at each start [C][M]. Whether the module keeps sound without power is not known; plan for no.
* **Another source playing:** `dhxm` stops the REC channels only when it stops itself, not on a source change [C]. So they should go on recording under FM or CarPlay [I].
