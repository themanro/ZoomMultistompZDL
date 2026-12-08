#!/usr/bin/env python3
"""Build LFO.ZDL from lfo.c + manifest.json (8 knobs, live screen).

Writes lfo_params.h (knob slots and the knobs' value names), lfo_art.h (the
screen's fixed bottom half, the font, the rate and sync tables and the table of
effects it may move), compiles with the TI compiler, links with Aurora's proven
path, and writes dist/LFO.ZDL and its Effect Manager thumbnail.

The table of targets comes from src/custom/*: each effect whose build uses the
shared LineSel edit handlers (a knob is stored as value x 0.01) and whose state
starts with a 4-letter tag. lfo.c moves a slot's knob only when the OS's slot
record holds one of these effect IDs AND that slot's state carries the matching
tag. Rebuild LFO after adding an effect to make it a target.

    python3 src/custom/lfo/build.py
    ZVIS_EMU=<dir> python3 src/custom/lfo/build.py    # emulator copy, into <dir>
    LFO_STAGE=0|1 python3 src/custom/lfo/build.py     # hardware test stages, into build/probes/lfo-stage<n>/
"""

from __future__ import annotations

import json
import math
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent.parent
sys.path[:0] = [str(ROOT / "build"), str(ROOT / "src" / "airwindows" / "common"), str(HERE.parent / "common")]

from linker import LinkerConfig, ObjFile, link, params_from_manifest  # noqa: E402
from manifest_params import write_param_header  # noqa: E402
from zvis_build import Canvas, raw, c_bytes, dials, encode_zoom_rle, em_thumbnail  # noqa: E402
from zdl_size_guard import check as size_check  # noqa: E402
from slotmod_targets import targets  # noqa: E402
from stack_guard import check as stack_check  # noqa: E402

TI_ROOT = Path("/Applications/ti/ti-cgt-c6000_8.5.0.LTS")
CFLAGS = ["--c99", "--opt_level=2", "--interrupt_threshold=1", "--disable_software_pipeline", "-mv6740", "--abi=eabi", "--mem_model:data=far",
          f"--include_path={TI_ROOT}/include", f"--include_path={ROOT}/src/airwindows/common",
          f"--include_path={HERE.parent / 'common'}"]
LABELS = ("SLOT", "KNOB", "DEPTH")
CHARS = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ./-+"   # font index 0 = space, 1-10 = digits
CB_PER_S = 44100 / 8                                 # audio callbacks a second (8-sample blocks)
SHAPES = ("SINE", "TRI", "SAWUP", "SAWDN", "SQR", "RAND", "DRIFT")
# Sync: Off, then a cycle of this many beats (quarter notes).
# Quant: the scales, as semitones above the root (the knob's position). Names as on the screen and the pedal (5 letters).
QUANT = (("Off", ()), ("Chrom", tuple(range(12))), ("Major", (0, 2, 4, 5, 7, 9, 11)), ("Minor", (0, 2, 3, 5, 7, 8, 10)),
         ("Dor", (0, 2, 3, 5, 7, 9, 10)), ("Phryg", (0, 1, 3, 5, 7, 8, 10)), ("Lyd", (0, 2, 4, 6, 7, 9, 11)),
         ("Mixo", (0, 2, 4, 5, 7, 9, 10)), ("HMin", (0, 2, 3, 5, 7, 8, 11)), ("PMaj", (0, 2, 4, 7, 9)),
         ("PMin", (0, 3, 5, 7, 10)), ("Blues", (0, 3, 5, 6, 7, 10)), ("Whole", (0, 2, 4, 6, 8, 10)),
         ("5th", (0, 7)), ("Oct", (0,)))
SYNC = (("OFF", 0), ("4BAR", 16), ("2BAR", 8), ("1BAR", 4), ("1/2", 2), ("1/4.", 1.5), ("1/4", 1), ("1/8.", 0.75),
        ("1/4T", 2 / 3), ("1/8", 0.5), ("1/8T", 1 / 3), ("1/16", 0.25))


def enc(text: str, width: int) -> bytes:
    """Text as font indices, cut or padded with spaces to `width`."""
    out = [CHARS.index(ch) for ch in text.upper() if ch in CHARS][:width]
    return bytes(out + [0] * (width - len(out)))


def rate_hz(r: int) -> float:
    return 0.05 * 400 ** (r / 100)


def rate_text(f: float) -> str:
    if f < 0.995:
        return f"{f:.2f}"[1:] + "HZ"          # .55HZ
    if f < 9.95:
        return f"{f:.1f}HZ"                   # 1.2HZ
    return f"{f:.0f}HZ"                       # 12HZ


def font() -> bytes:
    out = bytearray()
    for ch in CHARS:
        rows = Canvas._FONT[ch]
        for col in range(3):
            out.append(sum(1 << r for r in range(5) if rows[r][col] == "1"))
    return bytes(out)


def background(cover=False):
    """cover: the still screen (Effect Manager, other firmware). Otherwise the live
    background, of which only the bottom half (rows 32-63) is stored."""
    c = Canvas()
    c.hline(0, 127, 36)
    dials(c, LABELS)
    if cover:
        c.draw_text("LFO", 1, 0)
        c.draw_text("MOVES A KNOB", 1, 6)
        c.hline(0, 127, 12)
        prev = None
        for x in range(1, 127):                   # two cycles of a sine
            y = int(round(24 - 9 * math.sin(2 * math.pi * x / 63)))
            if prev is not None:
                for yy in range(min(prev, y), max(prev, y) + 1):
                    c.pixels[yy][x] = 1
            prev = y
    return c


def c_floats(name, vals):
    return f"static const float {name}[{len(vals)}] = {{ " + ", ".join(f"{float(v):.9e}f" for v in vals) + " };\n"


def art() -> str:
    tg = targets()
    n = len(tg)
    maxes, names, knames = [], bytearray(), bytearray()
    for name, _, _, mx, kn in tg:
        maxes += mx + [0] * (9 - len(mx))
        names += enc(name, 10)
        for i in range(9):
            knames += enc(kn[i] if i < len(kn) else "", 5)
    rates = [rate_hz(r) for r in range(101)]
    print(f"[lfo] {n} targets: " + ", ".join(t[0] for t in tg))
    return ("/* generated by build.py */\n"
            + c_bytes("LFO_BG", raw(background())[512:]) + c_bytes("LFO_FONT", font())
            + c_floats("LFO_RATE_INC", [f / CB_PER_S for f in rates])
            + c_bytes("LFO_RATE_TXT", b"".join(enc(rate_text(f), 6) for f in rates))
            # Free running at the tempo: phase per callback = BPM x 100 x LFO_SYNC_K.
            + c_floats("LFO_SYNC_K", [0.0] + [1 / (100 * 60 * b * CB_PER_S) for _, b in SYNC[1:]])
            # Locked to the clock: phase = clocks x LFO_SYNC_C (24 clocks a beat).
            + c_floats("LFO_SYNC_C", [0.0] + [1 / (24 * b) for _, b in SYNC[1:]])
            + c_bytes("LFO_SYNC_TXT", b"".join(enc(t, 4) for t, _ in SYNC))
            + c_bytes("LFO_SHAPE_TXT", b"".join(enc(t, 5) for t in SHAPES))
            + f"#define LFO_NQ {len(QUANT)}u\n"
            + "static const uint16_t LFO_Q_MASK[LFO_NQ] = { " + ", ".join(str(sum(1 << n for n in q)) for _, q in QUANT) + " };\n"
            + c_bytes("LFO_QUANT_TXT", b"".join(enc(t, 5) for t, _ in QUANT))
            + "".join(c_bytes("LFO_T_" + k, enc(v, len(v))) for k, v in (
                ("LFO", "LFO"), ("OFF", "SLOT OFF"), ("SELF", "THIS LFO"), ("NOTOURS", "NOT OURS"),
                ("NOKNOB", "NO SUCH KNOB"), ("RANGE", "OUT OF RANGE"), ("FW", "OTHER FIRMWARE"),
                ("NOTEMPO", "NO TEMPO"), ("BPM", "BPM")))
            + f"#define LFO_NT {n}u\n"
            + "static const uint16_t LFO_TG_FX[LFO_NT] = { " + ", ".join(str(t[1]) for t in tg) + " };\n"
            + "static const uint32_t LFO_TG_TAG[LFO_NT] = { " + ", ".join(f"0x{t[2]:08X}u" for t in tg) + " };\n"
            + "static const unsigned char LFO_TG_NK[LFO_NT] = { " + ", ".join(str(len(t[3])) for t in tg) + " };\n"
            + "static const uint16_t LFO_TG_MAX[LFO_NT * 9u] = { " + ", ".join(map(str, maxes)) + " };\n"
            + c_bytes("LFO_TG_NAME", bytes(names)) + c_bytes("LFO_TG_KNOB", bytes(knames)))


def main() -> None:
    manifest = json.loads((HERE / "manifest.json").read_text())
    write_param_header(manifest, HERE / "lfo_params.h", "LFO")
    (HERE / "lfo_art.h").write_text(art())

    emu = os.environ.get("ZVIS_EMU")
    effect_name = manifest["effect_name"]
    audio_func = manifest["audio_func_name"]
    out_dir = Path(emu) if emu else ROOT / "dist"
    out_dir.mkdir(parents=True, exist_ok=True)
    obj = HERE / f"{effect_name.lower()}{'-emu' if emu else ''}.obj"
    out_zdl = out_dir / f"{effect_name}.ZDL"
    stage = int(os.environ.get("LFO_STAGE", "2"))
    defines = [*(["--define=ZV_HOST"] if emu else []), f"--define=LFO_STAGE={stage}"]
    variant = os.environ.get("LFO_VARIANT", "")       # test variants: "fast" (~30 frames a second), "noscreen"
    if variant == "fast":                              # zvis's own pace, ~30 frames a second (froze MIDISTOMP's buttons)
        defines.append("--define=LFO_FRAME_CBS=0u")
    elif variant == "noscreen":
        defines.append("--define=LFO_NOSCREEN")
    elif variant:
        raise SystemExit(f"unknown LFO_VARIANT {variant!r}")
    if stage != 2 or variant:                         # a test build: never into dist/
        out_dir = Path(emu) if emu else ROOT / "build" / "probes" / f"lfo-stage{stage}{'-' + variant if variant else ''}"
        out_dir.mkdir(parents=True, exist_ok=True)
        out_zdl = out_dir / f"{effect_name}.ZDL"
        manifest["fxid_version"] = f"0.9{stage}" if not variant else f"0.{ {'fast': 8, 'noscreen': 7}[variant]}{stage}"

    print(f"[lfo] compiling lfo.c -> {obj.name}")
    subprocess.run([str(TI_ROOT / "bin" / "cl6x"), *CFLAGS, *defines, "-c", str(HERE / "lfo.c"), f"--output_file={obj}"],
                   check=True, cwd=HERE)
    for junk in ("compiler.opt", "linker.cmd"):
        (HERE / junk).unlink(missing_ok=True)
    stack_check(TI_ROOT / "bin" / "cl6x", [*CFLAGS, *defines], HERE / "lfo.c", HERE)

    o = ObjFile(obj)
    externals = {s["name"] for s in o.symbols if s["name"] and s["shndx"] == 0}
    assert externals <= {f"_{audio_func}_Info"}, f"unexpected externals {externals}"
    for sec in o.sections:
        if sec["name"] in (".bss", ".far", ".fardata") or sec["name"].startswith(".switch"):
            assert sec["size"] == 0, f"unexpected {sec['name']} ({sec['size']} bytes)"
    audio_idx = next(s["idx"] for s in o.sections if s["name"] == ".audio")
    funcs = {s["name"]: s["shndx"] for s in o.symbols if s["type"] == 2 and s["shndx"]}
    label_secs = {i for nm, i in funcs.items() if nm.startswith("ZDL_GetLabel_")}
    stray = [nm for nm, i in funcs.items() if i != audio_idx and not nm.startswith("ZDL_GetLabel_")
             and not (nm.startswith("$C$") and i in label_secs) and not (emu and nm == "zv_in_ram")]
    assert not stray, f"functions outside .audio (a cross-section call froze the pedal): {stray}"

    link(LinkerConfig(
        materialize_init=True,
        effect_name=effect_name,
        screen_image=encode_zoom_rle(background(cover=True)),
        audio_func_name=audio_func,
        gid=manifest["gid"],
        fxid=manifest["fxid"],
        params=params_from_manifest(manifest["params"]),
        obj_path=obj,
        output_path=out_zdl,
        fxid_version=manifest.get("fxid_version", "1.00").encode("ascii"),
        flags_byte=manifest.get("flags_byte", 0x01),
        audio_nop=manifest.get("audio_nop", False),
        dsp_cost=manifest.get("dsp_cost", 6.0),
        drop_unused_divf=True,
        knob_positions=[(2, 14, 46), (3, 55, 46), (4, 96, 46)],
        use_object_edit_handlers=False,
        synthesize_linesel_edit_handlers=True,
        synth_edit_start_index=2,
        knob3_blob_path="/tmp/__nonexistent__",
    ))
    size_check(out_zdl)
    if not emu:
        em_thumbnail(out_zdl)
    print(f"\n[lfo] done -> {out_zdl}")


if __name__ == "__main__":
    main()
