# Guided cards: the card commands the owner

The owner does not read documents and writes no notes (said 2026-11-26: "the
code shall command me what to do, with ample, but not excessive, amount of time
to perform an action"). **Every card, USB payload or script that needs a human at
the car must run itself as a guided, timed, on-screen script.**

How to build a whole excursion card around these rules (the update path, the card's shape, the
test ladder, the traps, the write-up), with a tested template: [excursion_cookbook.md](excursion_cookbook.md).

The engine lives in `sdk/python/g80guide/` (`x15_guide.py` engine,
`x15_osd.py` big-text screen, `x15_ask.py` touch questionnaire, `x18_strip.py`
top band). Reuse it; do not invent a new style. (The original
`tools/excursion15/` prototype and `docs/31_carplay_card_v2_spec.md` §5.9
reference design stay in `g80-lab` and `g80-app-carplay`.)

- **One instruction at a time**, at most 8 words and 60 characters, plain
  imperative words, keys named as printed on the car (`BACK`, `HOME`, `JOG`), in
  large text (host-mode screens 44 pt; the in-session strip at least 26 px).
- Every prompt shows `Step n of N` and a **live countdown** in whole seconds.
- **The card detects the action itself** (key via evdev, touch, USB, link state)
  and confirms with `OK` for 1.5 s, then moves on. The owner never waits out a
  timer after doing the right thing.
- **Time allowance = 4 s reading + the action time** (key 12-14 s, touch 12 s,
  plug in a phone/cable 45 s, leave-the-app action 25 s, one question 12 s,
  intro 8 s). Not done in time: `No response - moving on` for 2 s, record the
  outcome `timeout`, continue. Nothing may wait forever.
- **A run with no human at all must end by itself, safely, with a complete
  report.** Test this (unattended run in the emulator) before any car visit.
- **Never ask the owner to write down or remember anything**, and never ask what
  the card can measure. What only a person can see is asked afterwards as at
  most 6 big touch buttons (12 s each, default `no-answer`), and only when it
  applies. Answers go into the report.
- Anything that can trap the screen needs an exit that works without
  instructions (hard key read from evdev, on-screen button not under a video
  overlay, fixed run time) and must be proven in the emulator first.
- **Ask of every screen: "does it matter what we are covering?"** (owner,
  2026-12-10). When the owner only looks elsewhere (the HUD, the cluster) and
  answers, a full-screen window is fine. When the step needs the owner to act in
  an OEM app (set or cancel a route on the map, change a setting), nothing may
  cover or catch touches meant for that app's controls: use the ≤ 88 px top
  band (`sdk/python/g80guide/x18_strip.py`, never grabs) and open no question
  window during that step. Prove it in the emulator with a screen capture
  before and during the step (only the top band may change).
- The report folder on the card is the whole result. The closing screen is up to
  each card (no fixed wording; owner, 2026-11-30).
- Put the step texts and times in one table (as `x15_guide.TEXTS`) so a test can
  check the length rules and the time budgets.
- `human_excursion.md` (in `g80-lab`) gets a **three-line pointer only**: where
  the card is, "insert it, press Update, do what the screen says, bring the card
  back", and any physical prerequisite (for example the iPhone in the console
  port).
