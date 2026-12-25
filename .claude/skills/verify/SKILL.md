---
name: verify
description: Verify a ZDL effect or Patch Editor change before Roman puts it on his MS-70CDR. Runs the build guards, ID and name checks, Ziddle matcheck, a knob-by-knob sound check on the c6x bench, and a full-firmware boot with button presses. Use after any change to src/custom, src/airwindows, build/, dist/ or tools/patch_editor.html, and before saying a build is ready for a pedal test.
---

# verify

Roman's pedal is the slowest and most dangerous test. A freeze can need a recovery flash. So Claude finds the problems first, in the emulators, and hands Roman only builds that pass. Report "ready for a pedal test" only after every stage below passes, or name the stage that could not run.

## Rules

- Never use `/tmp` for the emulators or their inputs. macOS cleared it twice. Use `~/ziddle`, `~/zoom-ms-emulator/run`, or the session scratchpad.
- Never send live commands to the pedal (`ziddle pedal show` sends 0x33). Offline only.
- Do not commit. Roman commits. Keep his local DB lines (`tools/effects_db.json`, the inline DB in `tools/patch_editor.html`) out of anything you stage.
- Do not run Modwerk's full `pr:ready` or `check`. It locks his Mac.
- The emulators are necessary, not sufficient. Read "What a pass does not prove" before you report.

## Stage 1: build and static guards

For each changed effect `<fx>` (folder name under `src/custom` or `src/airwindows`):

```bash
python3 build_all.py <fx>
# size guard: not every build.py calls it, so run it on the output
python3 -c "import sys; sys.path.insert(0,'build'); from zdl_size_guard import check; print(check('dist/<Fx>.ZDL'))"
python3 build/dist_index.py               # always after touching dist/
python3 build/dist_index.py --check
python3 build/verify_release_init.py
python3 build/verify_release_displays.py
```

The stack guard runs only inside builds that import `build/stack_guard.py` (newer effects: LFO, ADSR, Osc, Chimera, Horizon, Aurora, Cloud, probes). If the effect's `build.py` does not call it, check the frame by hand: compile with `-k` and read the "Local Frame Size" comments in the `.asm`, or add the `stack_check` call to that `build.py`.

Check, and fail the stage if any is false:

| Check | Limit | Why |
|---|---|---|
| File size | ≤ 32,126 B, code+data ≤ 29,576 B | Bigger builds froze the pedal on load |
| Audio stack frame | ≤ 300 B | Chimera 0.01 at 900 B froze it |
| Basename | ≤ 8 characters, unique after truncation | `NAMLite-amptrec` + `NAMLite-smokey` froze boot |
| Effect ID | (gid, fxid) unique within its group, against `tools/effects_db.json` and stock IDs | Spool and TEcho4 both 8/409 froze the pedal at boot. A clash in another group is fine |
| Version | `fxid_version` bumped if the binary changed | The editor installer compares versions |
| No absolute code addresses | No jump tables or materialized code constants | See docs/SAFE-DSP-RULES.md and the 2026-09 linker bug |

Also read `docs/SAFE-DSP-RULES.md` once per session and check the change against it.

## Stage 2: Ziddle matcheck (parameter init)

```bash
~/ziddle/ziddle-source-1787802520/target/release/matcheck --params <knob count> --bypass 1 dist/<Fx>.ZDL
```

Exit 0 is a pass. Exit 1 means params do not materialize, or a handler failed. See docs/EMULATOR-TESTING.md §2.

## Stage 3: knobs and DSP load (c6x bench)

```bash
python3 .claude/skills/verify/knobcheck.py dist/<Fx>.ZDL src/<custom|airwindows>/<fx>/manifest_pedal.json
```

It turns each knob from 0 to max with the others at default and reports how much the sound changes. It also prints the bench's DSP line. Fail the stage on:

- **DEAD** knob: the knob changes the output by less than 0.1 %. This is the "knob does nothing" bug Roman has reported many times (Mangle, Hiss, Speed). Fix it before the pedal test.
- **SILENT** at defaults, **HOT** (peak > 1.5) or **NAN**.
- **Per-callback peak too high.** Crackle comes from peaks, not the average. Compare `cycles/block max` with the effect's previous build. A screen effect must spread drawing to ≤ ~3k cycles per step. For detail use `NAMCHECK_TRACE=trace.txt namcheck ...` (docs/SAFE-DSP-RULES.md).

If the effect needs firmware init (it calls through `ctx[]` in `_init`), the bench can be silent while the pedal plays. Then skip SILENT and rely on Stage 4.

If you changed DSP code, also compare with the previous build: run both with the same knobs and check that the change in output is the one you intended.

## Stage 4: full firmware boot (c6xboot)

This runs the real MS-70CDR 2.10 firmware with the effect in a patch. It finds boot freezes, button starvation and load clicks.

1. Build a file-system image that holds the new ZDL. Start from the stock parts in `~/zoom-ms-emulator/run/fw70/`. Add the effect with `tools/zoom_fs.py` (`stock ... --strip`, then `build`), the same way `run/fw70x/` was made. Keep the effect store under 700 blocks and 200 files.
2. Write a patch with the effect with `run/tools/patch.cjs` (it reuses the editor's encoder; keep the NZBITS setup or knob 8 is dropped).
3. Run the button test. `run/hz/all.sh` is the template: effect in slot 2, a type press at 8.2 s, a cursor press at 9.4 s, snapshots before and after:

```bash
../../../build/c6xboot ../<fw>/129_main_OS.bin -s 10.3 -q -flashfast -usb -sine 220 0.1 \
  -sysex 6500:F052006150F7 -sysex 7000:<patch> -press 8200:7 -press 9400:6 \
  -snap 8150:s8150.png -snap 9300:s9300.png -snap 10250:s10250.png > log.txt 2>&1
```

Pass when all are true:
- `halted=0` and no `ERROR` line.
- `underruns=0`.
- The screen changes after each press. Read the PNGs. If the picture moves but the presses do nothing, the buttons are starved (animated zvis screens did this on stock 2.10).
- `out.wav` has sound with the effect on.

4. If the change touches slots, add the same effect in slots 4–6 and run again.
5. For a visual record, run `node run/tools/timeline.cjs <RUN> "<title>"` and open it on the `emulator-runs` preview (port 7801).

Pins: 5/7 effect type, 4/6 cursor, 24/25/27 knob pushes, 35 footswitch. Knob turns use `-turn`.

## Stage 5: editor changes

If `tools/patch_editor.html`, `tools/editor.html` or a `tools/*.js` file changed:

```bash
for t in tools/tests/*.test.cjs; do node "$t" || echo "FAIL $t"; done
```

Then open the editor on the `patch-editor` preview (`.claude/launch.json`) and click through the changed control in the browser pane. Check the console for errors.

## What a pass does not prove

- Ziddle and the c6x bench do not model firmware readiness. `ctx[]` slots that exist in the emulator may be empty when `_init` runs on the pedal. Four `_init` builds passed here and froze the pedal.
- Big delay buffers cost real memory stalls that the emulator does not charge (Carillon + Horizon crackled at ~19k emulated peak).
- The 32 KB cap is proven on our layout only. Stock effects over 32 KB load, so the real cause is unknown.
- Sound quality needs Roman's ears.

## Report

Give Roman a short table: stage, result, and the numbers that matter (size, frame, cycles max, knob changes). Then say exactly what he must test on the pedal, for example: "Load Mangle in slot 2, turn Mangle 0 → 100, listen for the pitch smear." Install one effect at a time and check free blocks first.
