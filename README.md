# Wire

Sixteen strings on sixteen pads. Hit one and it rings; lean on the pad and a
bow takes it; the strings in tune with it ring along. Part of the **CrossPad
Synth** firmware kit (`synth`), with Choir, Acid and Drift.

How to play it:

1. **Hit a pad**: harder is louder and brighter. The colour is the note; pads
   of one colour are octaves, and those wake each other.
2. **Keep holding**: the bow comes. Pressure swells it and makes it grittier.
   Let go and the string rings out by itself.
3. **No pressure (mouse, keyboard)? Hold and turn the encoder**: that leans on
   every held pad.
4. **Swipe across the screen** to strum; touch a ringing string to stop it. A
   very light tap on a ringing pad stops that one. The power button goes back to
   the home screen.
5. **Encoder**: turn = the value shown, push = the next one: MATERIAL (nylon,
   steel, glass, light, and all between), BLOOM (how much the strings hear each
   other, and the room), TUNING, KEY. Change the last two while it rings: the
   strings slide there.

Tunings: OPEN, DUSK, HAZE, RAIN (five notes each, any pads together fit),
OVERTONE (the partials of one low string), TWINS (eight pairs, a hair apart).
All in pure ratios, so against a piano some notes are off: up to 31 cents in
HAZE, 49 (the eleventh partial) in OVERTONE.

On the board a side of the pad is the bow's place: left soft, right bright. A
firm press in the middle has no side.

What the encoder sets is kept when the CrossPad is switched off.

## How it works

A digital waveguide a string, a friction curve for the bow, and one bridge all
sixteen end on: a small rotation of their waves, which moves energy from
string to string and cannot make any (`src/WireEngine.hpp`). The picture is
the wave that is in each delay line, slowed down.

## Not there

No presets, no recording, no MIDI, no following a CrossPad on a computer's
screen.

## Build and test

Board: the kit is `config/profiles/synth.json` in platform-idf
(`-DCROSSPAD_FW_KIT=synth`), or `wire`, a kit of its own: there the power
button asks, then leaves it.

Host tests: `cmake -S tests -B tests/build -DCROSSPAD_CORE_DIR=<crosspad-core> && cmake --build tests/build && ctest --test-dir tests/build`

Demo: `tests/build/wire_render demo.wav 18 < tools/demo.score`

GPL-3.0-or-later.

## Changelog

- **0.5.0**: the settings are kept
- **0.4.0**: a pad's left and right reach further
- **0.3.0**: painted by hand, strength and side from both cells of a pad
- **0.2.0**: runs on the board
- **0.1.0**: first version

Measured on a rev 2.1 board: 34 % of one core struck, 49 % with sixteen strings bowed (without the
mixer around it); 34 kB of internal RAM while open.
