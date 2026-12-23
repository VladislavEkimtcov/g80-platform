# 52. The car patches its own "Apps" label

Status: **proven on a car (December 2026)**; every public release of the installer works this way (spec 70 §4.1).

## Why

The Apps installer renames the SiriusXM Data tile to "Apps". The text is in three label files,
`/app/share/AppHomeMenu/localization/DHAVN_AppHomeScreen_{en,es-na,fr-na}.qm`, which are Hyundai's bytes. A public
release cannot carry them, patched or not, and it cannot carry what is needed to read them out of an update either. On the
car the files are plain and about 10 KB each. So the installer carries `tools/qm_patch.py` and the sha256 of each file before
and after (`FACTORY` and `PATCHED` in `known_versions.txt`), and the car makes the patched files itself.

Before relying on that, a read-only card asked a car two questions (how such cards are built: `excursion_cookbook.md`).

## What was asked, and the answers

| Question | How | Answer |
|---|---|---|
| Does the unit's own Python make the same bytes as a Mac? | `qm_patch.py` run by the unit on its factory copies, output in `/tmp`, compared by sha256 and again on the Mac | **Yes**, all three files, Python 2.6.4, 0.48 to 0.53 s each |
| Is patching an already patched file harmless? | the same on the live files | **Yes**, the output is unchanged |
| Are the car's libraries the ones we link against? | sha256 of the 26 libraries our programs need (the whole `NEEDED` chain and the one `dlopen`) | **26 of 26** equal to the unpacked firmware of the same version |

The emulator had given the same answers first (18 checks, 0 failed).

## Learned on the way

* `/etc/version.txt` lists the build of **every region**, one per line, a Korean one first. Look for the line you need; never
  take the first one.
* The unit offers Update from a card in the SD slot very early: the card's program ran 21 s after boot.
* sha256 is in the unit's Python (`hashlib`).

## If a unit differs

A label file that is neither `FACTORY` nor `PATCHED` belongs to a version we do not know. The installer then changes
nothing. Never install a car-made file whose hash is not the expected one.
