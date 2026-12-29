# 64. Can our software get the radio's sound? Can the video chip encode?

Desk study, 2026-12-29. **[S]** factory source or header, **[C]** seen in the unit's binaries, **[M]** measured on a car, **[I]** inferred. Nothing here was tried on a car for
this purpose.

## 1. FM, AM and SiriusXM do not pass the processor

* **The tuners end in the audio chip beside MICOM.** MICOM's firmware has the tasks `TASK_RADIO` and `TASK_DIRANA_INIT` [C]: DiRaNA is NXP's family of car radio and sound
  processors. Which model, and how it is wired, is not known.
* **The factory's list of sources says the same** (`DHAVN_QRPMClient.h`) [S]: what the processor or the disc deck plays (USB, iPod, disc, Jukebox) exists as an `I2S` and an `SPDIF` source. FM
  (`0x10`), AM (`0x12`), SiriusXM (`0xB0`) and Bluetooth music (`0x70`) have no such pair: they reach the audio chip by themselves [I].
* **The amplifier gets one main channel for all of them.** MICOM asks for one `SPDIF` and two mono channels on the MOST ring once per boot, and not again when the source changes
  between FM, SiriusXM and our `0x61` [M]. So the choice is made before the ring, by MICOM.
* No factory program records a radio source. SiriusXM's instant replay is in its receiver module [C].

## 2. The processor's sound inputs

| Input | What is known |
|---|---|
| `hw:0,1` capture (S/PDIF) | the disc deck: its status word says DVD (`AES1=0x19`) [M]; UISM can loop it to the output |
| `hw:0,0` capture (analog) | does not open in either format tried [M]: probably not wired [I] |
| `hw:1,0,3` left | the cabin microphone, only while a mixed channel is open [M]; right is silent |
| `hw:1,0,2` | the phone app and Settings **play** the ring tone there [C]; its input: never tried |
| `hw:1,0,0`, `,1`, `,4`, `,5` | **capture never tried on a car** |

The kernel's name `radio-i2s-in` is no hint: the driver uses it for every one of these inputs [C].

**What the driver accepts** (kernel 7.65, `snd_card_ml7213i2s_capture`, `_playback`) [C]: only `S16_LE`; substreams 0 and 2 only 11.025, 22.05 and 44.1 kHz; 1, 4 and 5 only 16, 32 and
48 kHz; 3 only 16 kHz. Record in stereo: mono reads garbage on the microphone input [M]. The unit is the I2S master on all six, so a recording that runs is no proof that something is
connected. The first open of a substream after a boot also writes a codec's registers over I2C (bus 1, address 0x1A), with a table that depends on the rate; the factory's apps cause this
at 16 kHz and in the 44.1 kHz family. To add no new kind of write, open 1, 4 and 5 at 16 kHz once before 48 kHz: the driver does it only once per boot.

**Open, for a car:** record each untried input for some seconds with FM and with SiriusXM on. Silence on all of them = no way without changing MICOM's firmware, which we do not do. In the
emulator such a recording hangs its program until a restart, so a card must not wait for it.

## 3. The video chip can encode, by all signs

* The kernel in use (7.65) has the encoder's driver (`topaz_*_tnc`) and its firmware for H.264, MPEG-4 and H.263 built in; `emgd_drv_video.so` has the matching code
  (`tnc_h264es.c` ...) and asks an encoder table for its entry points; `libgstmixvideoplugin.so` has GStreamer encoders for the three formats, and `/usr/bin/h264encode` is a test
  program [C]. Intel names hardware encoding of H.264 and MPEG-4 as a feature of the Atom E6xx.
* **Never run on a car by us.** Size, speed and whether it works beside decoding are open. The emulator has no such chip.
* It does video only: no use for AC-3 or an upmixer.
