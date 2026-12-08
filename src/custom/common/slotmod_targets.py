"""The effects a modulator (LFO, ADSR) may move: this project's effects in src/custom/* whose
build uses the shared LineSel edit handlers (a knob is stored as value x 0.01) and whose state
starts with a 4-letter tag. The modulators compile this table in and check the OS slot record's
effect ID and that tag before every write; build/extract_effect_db.py marks the same effects
(lfoTarget) for the editor's cables. Rebuild the modulators after adding an effect."""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def targets():
    """(name, fxid, tag, knob maxes, knob names) of every effect LFO may move."""
    out = []
    for d in sorted((ROOT / "src" / "custom").iterdir()):
        b = d / "build.py"
        if not d.is_dir() or not b.exists():
            continue
        src = b.read_text()
        if "synthesize_linesel_edit_handlers=True" not in src and not re.search(r"from zvis_build import[^\n]*\bbuild\b", src):
            continue                                  # another edit-handler setup: knob storage not proven
        m = d / "manifest_pedal.json"
        if not m.exists():
            m = d / "manifest.json"
        if not m.exists():
            continue
        j = json.loads(m.read_text())
        if j["gid"] != 8:
            continue
        tag = None
        for c in sorted(d.glob("*.c")):
            if c.name == "host.c":
                continue
            for mm in re.finditer(r"#define\s+\w*MAGIC\w*\s+0x([0-9A-Fa-f]{8})u?", c.read_text()):
                v = int(mm.group(1), 16)
                s = v.to_bytes(4, "big").decode("latin-1")
                if all(ch.isdigit() or "A" <= ch <= "Z" for ch in s):
                    tag = v
                    break
            if tag:
                break
        if not tag:
            continue
        params = [p for p in j["params"] if p.get("type", "knob") != "switch"]
        out.append((j["effect_name"], j["fxid"], tag, [int(p.get("max", 100)) for p in params], [p["name"] for p in params]))
    fx = [t[1] for t in out]
    assert len(fx) == len(set(fx)), "two targets share an effect ID"
    assert all(len(t[3]) <= 9 for t in out)
    return out
