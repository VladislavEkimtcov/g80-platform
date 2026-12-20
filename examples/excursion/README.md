# Excursion template

A complete, tested excursion card to start from: a read-only **unit survey** (software versions, Python and its
modules, storage, input devices, the display, the tools on the unit) with three guided steps and one touch
question. Read [docs/excursion_cookbook.md](../../docs/excursion_cookbook.md) first.

```sh
examples/excursion/new_excursion.sh 27 ~/my-lab/excursion27      # a copy with the names filled in
python3 ~/my-lab/excursion27/test_x27.py                          # host tests (seconds)
G80_UPDATE_DIR=<your factory update> ~/my-lab/excursion27/make_card.sh /Volumes/G80X27
G80_INSTANCE=1 G80_UPDATE_DIR=<...> ~/my-lab/excursion27/emulator_e2e.sh --boot   # needs your firmware dump
```

| File | What it is |
| :-- | :-- |
| `template/AppUpgrade` | what the head unit runs: finds its own card, one run at a time, verified copy, detached worker, report saved and verified |
| `template/xnn_run.py` | the screens and the measurement (Python 2.6 on the unit); every text and time in one table |
| `template/make_card.sh` | builds the card: tests first, version + 1, `.ver` re-stamped, refuses the map card and an armed cartridge |
| `template/test_xnn.py` | host tests: text rules, budgets, an unattended run, a hang, safety, the card builder, py26 lint |
| `template/emulator_e2e.sh` | the real update path in `g80emu`: OK on the popup, an unattended run, a run with a tap, nothing changed |

As tested on 2026-12-20: host 71/71; emulator (instance 1, overlay `gopro`) 22/22. The popup came 72 s after the
card went in, OK started the card, and the survey ran on the unit's Python 2.6.4 with GTK at 1280x720. An
unattended run and a tapped run both ended by themselves with their reports saved to the card.
Keep your own excursions in your own repository; this one stays the template.
