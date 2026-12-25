# Instructions for Claude

Custom ZDL effects and the Patch Editor for the Zoom MS-70CDR (firmware 2.10). Read this file first, then `HANDOFF.md`, `docs/SAFE-DSP-RULES.md` and `docs/EMULATOR-TESTING.md`.

## Hard pedal limits

A build that breaks one of these can freeze the pedal and need a recovery flash.

| Limit | Value | Why |
|---|---|---|
| ZDL file size | ≤ 32,126 B; code+data ≤ 29,576 B | Larger builds froze on load. `build/zdl_size_guard.py` |
| Audio stack frame | ≤ 300 B | Chimera 0.01 at 900 B froze. `build/stack_guard.py` |
| File basename | ≤ 8 characters, unique after truncation | Two `NAMLite-…` files froze boot |
| Effect ID | (gid, fxid) unique within its group | The pedal keys on both. A clash across groups is fine; Spool and TEcho4 both 8/409 froze boot |
| Version | Bump `fxid_version` on every binary change | The editor installer compares versions |
| DSP budget | Patch total < ~228 | The pedal says "DSP Full" between 224.4 and 228.4 |
| Effect store | 700 blocks × 4,090 B, 200 files; stock effects use 683 blocks | Overfill froze the pedal. Install one effect at a time |
| Code addresses | Never an absolute code address (jump tables included) | The 2026-09 `_init` freeze. See SAFE-DSP-RULES.md |

Crackle comes from per-callback peaks, not the average. Spread screen drawing to ≤ ~3k emulated cycles per step.

## Workflow

- After touching `dist/`, run `python3 build/dist_index.py`.
- Before you hand Roman a build for a pedal test, run the `verify` skill (`.claude/skills/verify/`). It runs the guards, Ziddle `matcheck`, a knob check and a full-firmware boot.
- The emulators are necessary, not sufficient. They do not model firmware readiness or memory stalls. Say what the pedal test must check.
- Emulator, Ziddle and pedal work runs on Roman's Mac (`~/zoom-ms-emulator`, `~/ziddle`), not in a cloud sandbox.
- Never put emulators, inputs or builds in `/tmp`. macOS cleared it twice.
- Never send live commands to the pedal (`ziddle pedal show` sends 0x33).

## Git

- Roman commits and pushes. Do not commit or push unless he says so.
- Keep Roman's local effect DB lines out of commits: `tools/effects_db.json` and the inline DB in `tools/patch_editor.html`. Stage only your own diff.
- Do not run Modwerk's full `npm run pr:ready` or `check`. It locks his Mac. Run targeted tests.
