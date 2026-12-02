# SlotPrb: can an effect move another effect's knob?

A hardware probe for a modulator effect: an effect in one slot that moves a knob
of one of our effects in another slot, with no editor connected. MS-70CDR 2.10
and MIDISTOMP only. On any other firmware it shows `FW NO` and reads nothing.

Build (to `build/probes/slotprb/`, never `dist/`):

    python3 src/hardware_probes/slotprb/build.py

Effect ID 7/448 (SFX group). Audio passes through untouched.

## What it reads and writes

- **Its own slot block.** MIDISTOMP's reverse engineering says each slot has a
  212-byte state block at `0x11F03000 + 212 x slot`, that this block is the
  `ctx` the effect gets, and that word 1 is the params pointer (`ctx[1]`).
- **The other five blocks:** their params (on/off and knobs 1-2), the effect
  ID word from the OS's slot records (`0xC009BF58 + 44 x slot`, +4, as zvis
  reads it), and the first word of their arena. Our effects keep a 4-letter
  tag there: `RING`, `SCOR`, `SPEC`, `SKU4`, `LOO2`, `HZN1`, `AUR1`, `CLD1`.
- **With Target 1-6, one knob of that slot.** It dips the knob from where it
  is down to 0 and back, at the Rate knob's speed. Our effects store a knob
  as value x 0.01, so the dip never leaves the knob's own range. It refuses this
  slot (`SELF`), a slot without valid params (`NO PARAMS`), a slot without one
  of our tags (`NOT OURS`, so never a Zoom effect), and a value outside 0-1
  (`RANGE`). Target 0, a different Knob, or the probe switched off puts the
  knob's value back.
- **Every callback** it checks whether the value it wrote last time is still
  there. `HELD` counts yes. `LOST` counts no: you turned that knob, or the
  firmware rewrites params on its own. When it loses a value, it takes the new
  one as the knob's value.

## Knobs

| Knob | What it does |
| --- | --- |
| Target | 0 only looks. 1-6: the slot whose knob it moves |
| Knob | Which of the target's knobs, 1-9 (0 counts as 1) |
| Rate | Dip speed: 0 about 8 s per dip, 100 about 0.25 s |

## The screen

An example (the values are made up):

```
SLOTPRB  FW OK  SELF 2
CTX 11F030D4 OK
 1 ON 01A70008 HZN1 .500 .600
+2 ON 01C00007 SLPR .010 .010
 3 --  ...
...
TEST S1 K9 B .500 N .312
HELD 004512 LOST 000000
```

Row 1: the firmware check and this probe's slot (1-6); if it doesn't match where
you put SlotPrb, note that too. Row 2: its `ctx` address
and whether that is `0x11F03000 + 212 x slot`. Then one row per slot: `+` marks
the probe, on/off, the effect ID word in hex, the arena tag (`----` = none, not
ours), knobs 1 and 2 as stored. Then the test: target slot and knob, B = the
knob's own value, N = the value written last, and the HELD and LOST counters.

## How to run it

Back up first (the editor's Backup). Install `build/probes/slotprb/SlotPrb.ZDL`
with the editor or Effect Manager.

1. **Look only.** Make a patch with Horizon in slot 1 and SlotPrb in slot 2
   (any other slots as you like). Open SlotPrb's screen. Write down rows 1-2 and
   the slot rows, or take a photo.
2. **Turn a knob elsewhere.** Turn Horizon's Size knob, go back to SlotPrb's
   screen: does slot 1's first value follow?
3. **Write test.** On SlotPrb set Knob 9 (Horizon's Mix), Rate 30, then Target 1.
   Play: Horizon's tail should fade out and back every few seconds. Watch HELD
   and LOST on the screen.
4. **Put back.** Set Target 0. Horizon's Mix should be where you left it.
5. **Refusals.** Put a Zoom effect in a slot and target it: `REFUSED NOT OURS`,
   and its sound must not change.

## What the answers mean

| What you see | Means |
| --- | --- |
| `CTX ... OK` | The slot block address is right: a modulator can find every slot |
| Slot rows show our tags and values that follow the knobs | It can read the other slots |
| Mix fades and HELD climbs, LOST stays 0 (or counts only your knob turns) | Writing works: a modulator effect is possible |
| HELD stays 0 and LOST climbs every callback | The firmware puts the value back each time: writing to params won't work |
| Mix fades only while SlotPrb's screen is up, or not at all with HELD climbing | The target reads its knobs from somewhere else, or only on some events |
| `FW NO` | Not the 2.10 firmware this was written for |
