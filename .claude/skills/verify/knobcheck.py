#!/usr/bin/env python3
"""Knob and output check for one built ZDL, on the c6x emulator's c6xzdl bench.

    python3 .claude/skills/verify/knobcheck.py dist/Taffy.ZDL src/custom/taffy/manifest_pedal.json

For each knob: run with every knob at its default, then this knob at 0 and at max.
Reports, per knob, how much the output changes. Flags:
  DEAD     the knob changes the output by less than 0.1 % of its level
  SILENT   output RMS below -80 dBFS at defaults
  HOT      output peak above 1.5 (clipping / runaway)
  NAN      non-finite samples
Exit 1 if any flag is raised.

Limits: c6xzdl does not run firmware init, so effects that need the OS (_init through
ctx[]) can be silent here and fine on the pedal. Use c6xboot for those. A knob whose
effect is time-based (a slow LFO) may need --seconds raised.
"""
import argparse, json, math, os, random, re, struct, subprocess, sys, tempfile, wave
from pathlib import Path

C6XZDL = Path.home() / "zoom-ms-emulator/build/c6xzdl"


def make_input(path, seconds):
    """Guitar-like plucks (decaying saw + noise burst) at 44.1 kHz stereo 16-bit."""
    sr, rnd = 44100, random.Random(7)
    notes = [110.0, 146.8, 196.0, 164.8, 220.0, 82.4]
    n = int(sr * seconds)
    out = []
    for i in range(n):
        t = i / sr
        k = int(t / 0.5)
        f, tn = notes[k % len(notes)], t - k * 0.5
        env = math.exp(-tn * 6.0)
        saw = 2.0 * ((f * tn) % 1.0) - 1.0
        burst = rnd.uniform(-1, 1) * math.exp(-tn * 80.0)
        s = 0.35 * env * (0.8 * saw + 0.2 * burst)
        v = int(max(-1, min(1, s)) * 32767)
        out.append(struct.pack("<hh", v, v))
    with wave.open(str(path), "wb") as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(sr)
        w.writeframes(b"".join(out))


def run(zdl, wav, knobs, tmp, tag):
    out = Path(tmp) / f"{tag}.f32"
    r = subprocess.run([str(C6XZDL), str(zdl), str(wav), str(out), *map(str, knobs)],
                       capture_output=True, text=True, timeout=600)
    if r.returncode != 0 or not out.exists():
        sys.exit(f"c6xzdl failed ({tag}):\n{r.stdout[-800:]}\n{r.stderr[-800:]}")
    data = out.read_bytes()
    samples = struct.unpack(f"<{len(data)//4}f", data)
    load = [l for l in r.stdout.splitlines() if re.search(r"load|cycles", l, re.I)]
    return samples, load


def rms(x):
    return math.sqrt(sum(v * v for v in x) / max(1, len(x)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("zdl"); ap.add_argument("manifest")
    ap.add_argument("--seconds", type=float, default=3.0)
    a = ap.parse_args()
    params = json.loads(Path(a.manifest).read_text())["params"]
    defaults = [p.get("default", 0) for p in params]
    flags = []
    with tempfile.TemporaryDirectory() as tmp:
        wav = Path(tmp) / "in.wav"
        make_input(wav, a.seconds)
        base, load = run(a.zdl, wav, defaults, tmp, "default")
        level = rms(base)
        peak = max((abs(v) for v in base), default=0)
        print(f"defaults {defaults}: rms {20*math.log10(level+1e-12):.1f} dBFS, peak {peak:.2f}")
        for l in load[-3:]:
            print("  " + l.strip())
        if any(not math.isfinite(v) for v in base): flags.append("NAN at defaults")
        if level < 1e-4: flags.append("SILENT at defaults")
        if peak > 1.5: flags.append(f"HOT at defaults (peak {peak:.2f})")
        for i, p in enumerate(params):
            lo = list(defaults); lo[i] = 0
            hi = list(defaults); hi[i] = p.get("max", 100)
            a0, _ = run(a.zdl, wav, lo, tmp, f"k{i}lo")
            a1, _ = run(a.zdl, wav, hi, tmp, f"k{i}hi")
            m = min(len(a0), len(a1))
            diff = rms([a0[j] - a1[j] for j in range(m)])
            rel = diff / (max(rms(a0), rms(a1), 1e-9))
            pk = max(max((abs(v) for v in a0), default=0), max((abs(v) for v in a1), default=0))
            mark = ""
            if rel < 1e-3: mark = "DEAD"; flags.append(f"DEAD knob {i+1} {p['name']}")
            if pk > 1.5: mark += " HOT"; flags.append(f"HOT knob {i+1} {p['name']} (peak {pk:.2f})")
            if any(not math.isfinite(v) for v in a0 + a1): mark += " NAN"; flags.append(f"NAN knob {i+1} {p['name']}")
            print(f"knob {i+1:>2} {p['name']:<10} 0..{p.get('max',100):<4} change {100*rel:6.2f} %  peak {pk:.2f} {mark}")
    print("\nFLAGS: " + ("; ".join(flags) if flags else "none"))
    sys.exit(1 if flags else 0)


if __name__ == "__main__":
    main()
