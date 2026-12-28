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
