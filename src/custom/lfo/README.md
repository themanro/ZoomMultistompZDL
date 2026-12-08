# LFO

Moves one knob of one of this project's effects in another slot, with no editor
or computer connected: a slow sweep of Horizon's Size, a wobbling filter, a Mix
that breathes in time with the band. Your sound passes through LFO untouched;
it only turns the other effect's knob.

MS-70CDR, Delay group, effect ID 425. File: [dist/LFO.ZDL](../../../dist/LFO.ZDL).
Needs firmware 2.10 or MIDISTOMP. On other firmware it does nothing.

## Knobs

| Knob | What it does |
| --- | --- |
| Slot | Off, or the slot (1-6) of the effect to move |
| Knob | Which of that effect's knobs, 1-9 |
| Depth | How far: 100 moves the knob over its whole range |
| Rate | 0.05 Hz to 20 Hz (50 = 1 Hz). Not used while Sync follows a tempo |
| Shape | Sine, Tri, SawUp, SawDn, Sqr, Rand (a new value each cycle), Drift (glides to a new value each cycle) |
| Sync | Off, or one cycle per 4 bars, 2 bars, 1 bar, 1/2, 1/4., 1/4, 1/8., 1/4T, 1/8, 1/8T, 1/16 at MIDISTOMP's tempo |
| Mode | Mid: around the knob's position. Up: from it upward. Down: from it downward |
| Quant | Off, or a scale the movement snaps to: Chrom (every step), Major, Minor, Dor, Phryg, Lyd, Mixo, HMin (harmonic minor), PMaj and PMin (pentatonic), Blues, Whole (whole tone), 5th (root and fifth), Oct (root only) |

The target knob's own position is the centre (Mid) or the starting point (Up,
Down). Turn it while LFO runs and the movement follows. Switch LFO off, set
Slot to Off, or pick another Slot or Knob, and the knob goes back where you
left it.

Quant counts in the target knob's own steps, from its position as the root.
On [Osc](../osc/)'s Note a step is a semitone, so the note you set is the key:
Shape Rand with Quant Minor plays random notes of that minor scale. If a note
would land past the knob's range, it takes the nearest note of the scale inside
it. On other knobs the steps are the knob's own numbers, so a scale gives an
uneven staircase.

With Sync on a MIDISTOMP pedal, LFO follows the tempo (tap, the patch's TEMPO
or MIDI clock). While MIDI clock runs it locks to the bar: a 1-bar cycle starts
on every downbeat. Without MIDISTOMP, Sync shows NO TEMPO and Rate is used.

## In the MultiStomp Editor

A slot running LFO has an output jack on its Slot knob. Drag the cable onto
another slot's knob jack and the editor sets LFO's Slot and Knob to it. The
cable follows those two knobs. Pull it out to move it; drop it on nothing and
Slot goes to Off. It only plugs into the effects listed below.

## Screen

The header shows the slot and effect it moves, the knob, the scale if Quant is on, the shape, and the rate
or the sync and tempo. Below it, the knob's movement scrolls by, two cycles
across the screen at any rate. Like the other live screens it updates about
30 times a second, or about 5 on MIDISTOMP: at 30, a pedal running MIDISTOMP
2.0.4 stopped responding to its buttons while LFO's screen was up. What the header says when it can't move a knob:

| Header | Means |
| --- | --- |
| SLOT OFF | Slot is Off |
| THIS LFO | Slot points at LFO itself |
| NOT OURS | That slot is empty, or holds a Zoom effect or an effect from another collection. LFO never touches those |
| NO SUCH KNOB | That effect has fewer knobs |
| OUT OF RANGE | That knob holds a value LFO doesn't expect. It leaves it alone |
| OTHER FIRMWARE | Not firmware 2.10 or MIDISTOMP |

## What it can move

This project's effects whose knobs are stored the usual way: Aurora, Carillon,
Chimera, Chopdly, Cloud, Corrupt, Deform, Dissolve, Droplets, Dustbox, GenLoss,
Gyre, Horizon, HorizonL, Howl, Hydra, Klang, Loop, Mangle, Microloom, OTT,
Rewire, Ring, Rooms, Scope, Skull, Spectrum, Spiral, Stasis, Taffy, Tonic and
another LFO. Not Zoom's effects, other collections' effects, Arrakis, Flower,
Reel, Scorch or Shatter.

- **It writes straight into the effect's knob storage.** Zoom's own knob code
  never runs, so it is never called from the audio processing, which froze the
  pedal in MIDISTOMP's tests. That is also why only our effects: Zoom's
  effects convert a knob's value in their own code.
- **It checks before every write** that the slot holds one of the effects
  above. It checks both the effect ID the pedal keeps for that slot and the
  effect's own tag in its memory. Swap a Zoom effect into that slot and LFO
  lets go at once.
- **The pedal's screen doesn't show the movement.** The target knob's number
  stays where you set it, the saved patch doesn't change, and the editor shows
  the knob's own position.
- **One LFO per knob.** Two on the same knob fight. Two LFOs on different
  knobs, even of the same effect, are fine. One LFO can move another LFO's
  Rate or Depth.
- **Removing LFO from the patch while it runs** leaves the knob wherever it
  was at that moment, until you turn it or reload the patch.

## How it was proven

[src/hardware_probes/slotprb](../../hardware_probes/slotprb/) checked the slot
blocks and the write on an MS-70CDR running MIDISTOMP 2.0.4 (2026-12-02):
Horizon's Mix followed the probe with no editor connected. LFO itself was then
tried on the same pedal, in steps (`LFO_STAGE=0|1` and `LFO_VARIANT=fast|noscreen`
build test copies into `build/probes/`): the file alone was fine, the screen at
30 frames a second starved the buttons, at 5 it didn't, and the full LFO moves
Horizon's Mix. The effect ID check reads the OS's slot records at
`0xC009BF58` (zvis.h's `fxids`); `0xC00EE748` next to it is the screen's slot
map, which holds a slot number, not an ID.

## Building

    python3 src/custom/lfo/build.py

Writes `dist/LFO.ZDL`, its Effect Manager thumbnail and the generated headers
(`lfo_params.h`, `lfo_art.h`). The table of effects it may move is built from
`src/custom/*` (each effect's ID, tag and knob ranges): rebuild LFO after adding
an effect.
