# 63. The car's sound settings, and how a program reads them

What the Sound screen of the head unit changes is kept by the MICOM and done by the amplifier; the unit itself plays every source untouched. So a program that wants to
know how the car sounds has to ask the MICOM. [code] = read in the factory's own source and headers on the unit, [car] = seen on a car (a 2017 G80 with the 9.2" unit
and the Lexicon amplifier), [emu] = in the emulator.

## 1. Asking

Session bus of `meego`, service `com.lge.car.micom`:

| What | Object, interface | Call | Answer |
|---|---|---|---|
| sound settings | `/`, `com.lge.car.micom.audioif` | `ProcessAudioControlMessage(UInt16 0x0210)` | `0x8210` and 16 bytes [car] |
| volumes | the same | `ProcessAudioControlMessage(UInt16 0x0211)` | `0x8211` and 52 bytes, one for each source [car]; byte 47 is source 0x61 (Jukebox) [car] |
| one setting | the same | `ProcessAudioControlMessage(UInt16 0x0114, Byte number, Byte value)`, no reply | none; ask 0x0210 again |
| amplifier version | `/SysInfo`, `com.lge.car.micom.sysinfo` | `LgeDBus_AskAMPVersion()` | 5 bytes [code] |

Root cannot use that bus: a root program starts a helper as `meego`. Every message is also in `/log_data/log/log.log` (`MW to Micom(6) : 02 10 ...`, `MICOM to MW(6) : 82 10
...`): the settings of earlier days can be read there without a program.

## 2. The bytes of 0x8210

The place in the answer is the number in 0x0114, for the first twelve.

| Byte | Setting | Values |
|---|---|---|
| 0, 1, 2 | bass, mid, treble | 0 to 20; 10 is "0" on the screen [car] |
| 3, 4 | balance, fader | 0 to 20; 10 is the middle [car]. Which end is which: not measured |
| 5 | Variable EQ | 0x40 on a car without that menu [car] |
| 6 | Speed Dependent Volume | 0, 1 |
| 7 | Surround Sound | 0, 1 |
| 8 | touch beep | 0, 1 |
| 9 | volume ratio (navigation against music) | 2 [car] |
| 10 | Quantum Logic, or VIP Sound where the car has that | 0, 1 |
| 11 | PowerBass | 0, 1 |
| 12 | welcome sound [code] | |
| 13 to 15 | not known | 0 [car] |

## 3. Changing them

The factory's Sound screen sends 0x0114 once for each step of a slider and waits 0.1 s between two [code]. Only set what the Sound menu of that car has, only its values, and put
back what was there, also after a crash and after power was lost: the MICOM keeps a value without power. The Sound screen has its own copy of the settings (table
in `/app/data/app_settings/SettingsScreenSettings.db`, keys 24 to 36, 42, 72); whether it asks again when it opens is not known, one more reason to put them back.

## 4. The way of the music

`aplay -D hw:0,1` (S/PDIF, 48 kHz, 16 bit, stereo) with main source 0x61 goes to the amplifier over MOST; a 5.1 AC-3 stream in IEC 61937 on the same device is decoded by the
amplifier, each channel to its own speakers [car]. Nothing on the unit filters it. PulseAudio is only in the way of the programs that use it: it resamples to 48 kHz.

The unit's kernel is built without `/proc/asound/card*/pcm*` (no `status`, no `hw_params`) [car], so a program cannot look up the rate or format another program plays at. For its own
sound, `aplay -v` prints what the device really took; `/proc/<pid>/fd` shows which program has `/dev/snd/pcm*` open.

## 5. What the amplifier makes of stereo

Measured on one car [car] (2017 G80, Lexicon, settings of §2; microphone at the passenger seat, 250 Hz to 2 kHz): each of the six channels alone by AC-3, then stereo sweeps, and the
stereo explained as copies of the channels. Gains are against the same channel played alone.

* **Surround Sound off** is a fixed mix, not front stereo: left goes to front left 0.53, surround left 0.5 and center 0.23, all at the same time; right the same way.
* **Surround Sound on** depends on the signal (a steered matrix): front 0.7, center more for sound that is the same in both channels, and the surrounds get the sound about 5.6 ms late and
  inverted (-0.3 to -0.4), with weaker copies at about 10 and 12 ms. Sound that is the same in both channels keeps a late copy in the rear.
* At the seat the sound that comes 5 to 30 ms late is then about as strong as the direct sound or stronger (left +4 dB, both the same +1 dB; with Surround off -6 dB both). No tone control removes that.
* A 5.1 AC-3 stream gives a program each channel by itself (§4, measured with Surround Sound off; whether the switch does anything to AC-3 was not measured).

Which product does this is not known: the head unit's software has a setting named Quantum Logic, but this car's menu shows only "Surround Sound".

## 6. A screen of our own inside the car's Sound menu

The Settings app (`AppSettings`) reads its screens from plain QML files in `/app/share/AppSettings/qml/` (QtQuick 1.1) [code]. The right side of Sound > Premium Sound > Surround Sound is one
small file, `DHAVN_AppSettings_Sound_Surround.qml`, which in the factory's version only shows a text. `core/settings/SurroundPane.qml` takes its place: one way of playing stereo at a time, with
a picture of which speaker plays (the unit's own cabin picture from the Balance screen, used in place). What plays it: spec 30 section 14.

* The wheel and a tap change the entry, jog left and BACK leave as before, the factory's on/off line and the picture follow each other, and the MICOM gets `0x0114 07 01` / `07 00` only when
  the switch really changes [emulator].
* The factory's menu opens this screen with the same push that switches surround. Ours takes that one switch back, so opening changes nothing [emulator].
* QML's own storage works in the Settings app: `openDatabaseSync("g80sound", ...)` is an sqlite file in `/home/meego/.local/share/data/QML/OfflineStorage/Databases/`, on the writable partition
  (`/home` is a link to `/rw_data/home`) [emulator].
* The system installer replaces the file as it does the others: only when it is the factory's by hash, with a backup, and `restore` puts it back. A Settings app that already runs keeps the old screen until
  the unit restarts, which the installer does anyway.
* Only CarPlay's music goes through our player. Radio and Bluetooth music never pass the processor (docs/64), and the Surround app plays files that are 5.1 already.
* The Arabic screens (`qml_arab/`) keep the factory's file.

**Equally loud.** From the measured answers of section 5 (ITU loudness at the seat, 9 songs of different artists): against stereo with Surround Sound off, Front Stage needs 0.2 dB more (SD 0.65), Light Room 1.5 (0.4),
Studio 5.1 1.0 (0.45). g80-sound adds 0, 1.3 and 0.8 dB; the front channels alone have no room for more.

**The unit's encoder:** `ffenc_ac3` takes 6 channels of 32-bit float straight from `fdsrc` (caps `audio/x-raw-float,rate=48000,channels=6,width=32,endianness=1234`, no `audioconvert`, no channel positions) in the order
front left, front right, center, LFE, rear left, rear right, and changes no level: six tones came back each in its channel at -15.1 dB as sent [emulator, decoded with ffmpeg]. The first frame comes after 0.35 s, 1.2 s the first time.

Not tried in the car yet.
