# 62. The Bluetooth module, and how to share it with the phone app

2026-12-28. How the head unit talks to its Bluetooth module, and how a program of ours can use it for a while without breaking the phone.
Sources: the factory Bluetooth library and phone app (disassembly), the module's firmware, and the module's lines in a car's logs. **[car]** = seen
on a car, **[emu]** = seen in the emulator with the unit's real phone app, the rest is read from code and **not yet tried on a car**.

An app does not need any of this: it asks the launcher (`specs/30_launcher.md` §13).

## 1. The line

The module (LGIT) is on `/dev/ttyPCH0` and takes AT commands. Answers are lines `\r\n...\r\n`; a command ends with `OK` or with an error line. It knows five
devices, in the places P0 to P4; phones count.

**An error line is `&ECA:<n>:<command>`**, for example `&ECA:1003:BDI` [module's firmware]. A bare `ERROR` comes only when the numbers are switched off (`AT&ECA`); they
are on from the start. The numbers that matter here:

| n | Meaning |
|---|---|
| 1003 | a parameter is out of range; the whole command is refused |
| 1004 | not in this state (below) |
| 1005, 1006 | already connected; not paired |
| 1010 | no place left for a pairing |
| 1011 | another device is connected |
| 1012, 5001 | not connected; no serial link |

**What it takes when [module's firmware]:** `AT&BDI=1`, `AT&PAIRQ`, `AT&SDP` and a serial `AT&BSCQ=...,0,32` are taken only at rest or with a device connected. While it
connects something, looks for a lost phone or searches, the answer is 1004. It connects by itself after the car has started and after a pairing. So 1004 means: ask again
in a moment. `AT&BTSTATE?` is always answered: `&BTSTATE:` and eight numbers, whose meaning is not worked out.

**A second device cannot be connected beside a phone [module's firmware]:** with one device connected, `AT&BSCQ=P<other>,0,<bits>` is refused with 1011. Searching, pairing and
`AT&SDP` go on beside a connected phone, the serial link of a dongle does not. The way out is the phone's: its Bluetooth off, or its link to the car ended.

| What | Command | Answers |
|---|---|---|
| search | `AT&BDI=1,<seconds, 1 to 600>,<devices, 1 to 20>` (without them: 15 s, 20 devices); `AT&BDI=0` stops, or 1004 when none runs | `&BDIN:I<n>,<len>,"<name>",<addr>,<class>` ... `&BDIN:END` |
| pair | `AT&PAIRQ=I<n>,<len>,"<pin>"` | `&PAIRR:0,R0,P<p>,<len>,"<name>"`, or `&PAIRR:<n>,R0`: 1 failed (a wrong PIN can be this, too), 2 wrong PIN, 3 no answer, 4 other |
| asked for a PIN | `AT&PAIRP=R0,0,<len>,"<pin>"` | the question: `&PAIRP:R0,...` |
| asked to compare a code | `AT&SSPP=R0,1` | the question: `&SSPP:R0,<type>,<addr>,...` |
| paired devices | `AT&LPBD` | `&LPBD:P<p>,<len>,"<name>",<addr>,<class>,...` ... `&LPBD:END` |
| services of a device | `AT&SDP=P<p>` | `&SDP:P<p>,...,<bits>`; bit 32 = serial port |
| connect, disconnect | `AT&BSCQ=P<p>,0,32`; `AT&BSCQ=P<p>,1,32` | `&BSCR:P<p>,...` |
| send | `AT&SPTX=<len>,"<bytes>"` | `OK` |
| received | | `&SPRX:<len>,"<bytes>"`; count the bytes, they may hold quotes and CR |
| forget | `AT&DPA=P<p>` | `OK` |

**Never ask for more than 20 devices.** The factory's header says 30, but the factory never sends a number, so nobody noticed: the module (02.03.29) refuses
`AT&BDI=1,12,30` with 1003 and does not search. Checked by running the module's own code for this command on the arguments. Launchers 1.16.0 to 1.19.0 asked for 30.

A phone is major class 2: `(class & 0x1F00) == 0x0200`.

**A search, step by step [code]:** the module looks around for the seconds given, then may still ask for names (a device that does not tell one is called `Unknown`), and only `&BDIN:END` says that it has ended. Until then
other orders meet 1004. So wait for the END, not for the time. How long the names take on a car is not known; the launcher waits up to 40 s more (1.18.1;
before, it cut the search off 4 s after its time). The factory header also names a `&BDIA` answer (address and class, no name); this module's firmware
(02.03.29) has no such text, only `&BDIN`. `AT&PAIRQ` takes an index of the last search only: there is no pairing by address. A device that is paired already needs no search: `AT&LPBD` has its place.

**A serial link to a phone is normal use:** the factory's Pandora and Aha apps talk to their counterparts on the phone this way (service bit 32, UUID 0x1101) while
its other services are connected [code]. The phone is the server, the unit connects. `AT&SDP` tells which phone has such an app open: an iPhone answered bits 31, no serial
port [car]; iOS gives apps none, so a counterpart can only be on Android.

## 2. Calls and the phone's state [car]

* `AT&CLCC?` lists the calls. No call: a bare `OK`. A call: `&CLCC:1,0,0,0,0,12,"<number>",145`, then `OK`.
* `+CIND:<1,0,0,0,3,0,5>`: service, call, call setup, held, signal, roaming, battery.
* `+CIEV:<index>,<value>` when one of them changes. Only index 1 has been seen; which one a call has is unknown. So after any `+CIEV`, ask `AT&CLCC?`.
* `+RING` when it rings (from code).
* `&BSCR:P0,0,0,<1|2|4|8|16>`: a service of the phone has connected; `&BSCR:P0,7`, `8` and `9` are progress.

## 3. The phone app

`AppBtPhone` holds the line open and reads it. Two readers steal bytes from each other, so it has to stand still while another program uses the line.

* **Not only its reading thread:** the rest of the app then finds the module silent and resets it (from code).
* **Not with SIGSTOP and SIGCONT:** it installs its crash handler for every signal it can catch, SIGCONT too. After each pause it ended and the
  unit started it again a few seconds later [emu].
* **`ptrace` works** [emu]: attach to every thread, detach without a signal, and the same process goes on as if nothing had been. Both programs are user
  `meego`, so it is allowed. If the holder dies, the kernel lets go.

## 4. In the emulator

There is no module, and without one the phone app ends at once. `emulator/bt_sim.py <dir> <device program> unit`, started within about 30 s of the boot, puts a
stand-in on `/dev/ttyPCH0`; then the phone app stays (`emulator/SHIMS.md` 5.13, `tests/emulator_bt.sh`).

## 5. Open, for a car

**No search of ours has worked on a car yet.** On 2026-12-28 an app looked for an OBD dongle (classic Bluetooth, serial port) and found nothing; a phone paired with the
same dongle minutes later. The launchers up to 1.19.0 asked for 30 devices, which the module refuses, and did not know its error lines, so they saw only silence. Launcher 1.19.1
asks for 20 and logs every line of the module. Whether that car's module runs the firmware read here was not checked (its software version ships it).

Does the module take a serial link to the connected phone itself (the factory code says yes)? How fast is it? What does the phone app do about a phone that came or went while it
stood still? Does another factory program wait for it?
