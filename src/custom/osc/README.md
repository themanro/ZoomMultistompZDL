# Osc

A tone generator in the chain: a note in one of five waves, through a low-pass
filter, with a square one octave down. Add it to your guitar, let it follow
your playing, ring-modulate your guitar with it, or play it alone.

MS-70CDR, Delay group, effect ID 427. File: [dist/Osc.ZDL](../../../dist/Osc.ZDL).
Works on any MS-70CDR firmware: it reads nothing from the firmware. Not yet
tried on the pedal.

## Knobs

| Knob | What it does |
| --- | --- |
| Note | C to B |
| Octave | 1 to 6. Octave 1 starts at C1 (32.7 Hz), octave 3 at C3 (131 Hz), A3 is 220 Hz |
| Wave | Sine, Tri, Saw, Sqr (square), Pulse (25%) |
| Level | How loud the tone is. In Ring: how much of the guitar is ring-modulated |
| Mode | Add: the tone plus your guitar. Gate: the same, but the tone follows the level of your playing and stops when you stop. Ring: your guitar times the tone. Solo: the tone alone |
| Tone | A low-pass filter on the tone: 80 Hz to 20 kHz |
| Fine | -50 to +50 cents. 50 is in tune |
| Glide | Slides to a new note: 0 jumps, up to about 2 s |
| Sub | A square one octave down |

Saw, Sqr and Pulse have smoothed edges (polyBLEP), so high notes don't alias.
The waves are set to about the same loudness.

## With LFO and ADSR

Osc's knobs are built to be [LFO](../lfo/) and ADSR targets. The LFO released
now (0.01) can't move them yet; the next LFO and the new ADSR effect can. Once
they are out:

- **Random notes:** LFO with Shape Rand on Note. Note is read in whole
  semitones, so the LFO plays notes, not slides (add Glide for slides). Depth
  sets the range: 100 covers the octave.
- **Vibrato:** LFO with Shape Sine on Fine, at a low Depth.
- **A synth voice:** Mode Solo or Add, ADSR on Level. Each pick plays the tone
  with the ADSR's shape.
- **A filter sweep:** ADSR or LFO on Tone.

In the MultiStomp Editor, drag a cable from the LFO's or ADSR's jack to an Osc
knob.
