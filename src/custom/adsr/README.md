# ADSR

An envelope that each note you pick starts, moving one knob of one of this
project's effects in another slot, with no editor or computer connected: a
filter that opens on every note, a reverb Mix that swells after each chord, a
delay that only repeats the attack. Your sound passes through ADSR untouched;
it listens to it and turns the other effect's knob.

MS-70CDR, Delay group, effect ID 426. File: [dist/ADSR.ZDL](../../../dist/ADSR.ZDL).
Needs firmware 2.10 or MIDISTOMP. On other firmware it does nothing. Tried on
the pedal.

## Knobs

| Knob | What it does |
| --- | --- |
| Slot | Off, or the slot (1-6) of the effect to move |
| Knob | Which of that effect's knobs, 1-9 |
| Depth | How far the envelope's peak moves the knob: 100 = its whole range |
| Attack | Rise to the peak: 0.5 ms to 2 s |
| Decay | Fall from the peak toward Sustain: 5 ms to 4 s |
| Sustain | The level held while the note rings |
| Release | Fall to 0 once the note has faded: 5 ms to 8 s |
| Sens | How soft a note starts it: 0 only hard picking (-10 dB), 100 the softest (-60 dB) |
| Dir | Up: the knob rises from where you set it. Down: it falls |

Put ADSR where it hears what you play: before the effect it moves, or anywhere
before effects that change the level a lot. It finds a pick as a jump in level
(to at least twice the level of the last 150 ms), at most one every 40 ms, and
only once the last one has settled, so the cycles of a low note don't count as
picks. A new pick starts the attack again from where the envelope is.

## Screen

The header shows the slot, effect and knob it moves, the stage (ATK, DEC, SUS,
REL) and the Sens level in dB. Below it, the knob's movement over the last
second, with a tick at each pick it heard. NOT OURS, NO SUCH KNOB and the rest
mean what they mean on [LFO's screen](../lfo/README.md#screen).

## In the MultiStomp Editor

As LFO: an output jack on its Slot knob; drag the cable onto another slot's
knob jack to set Slot and Knob. The editor's picture plays a simulated note
every 1.4 s through your Attack, Decay, Sustain and Release; it can't hear the
pedal.

## What it can move

The same effects as [LFO](../lfo/README.md#what-it-can-move), plus LFO and
another ADSR, with the same checks before every write: the effect ID the pedal
keeps for that slot and the effect's own tag. Zoom's effects and other
collections' effects are never touched.

## Building

    python3 src/custom/adsr/build.py

Writes `dist/ADSR.ZDL`, its Effect Manager thumbnail and the generated headers.
The pick detector was tuned on the emulator's plucked-note recording: four
notes, four picks at Sens 50 to 100 (a 10 ms follower found a second pick in
each low note).
