

import argparse
import json
import os
import sys

import numpy as np

import float_model
import parse
import provenance
import scales
import signals

DEFAULT_PATH = os.path.join(
    os.path.dirname(os.path.abspath(__file__)),
    "..", "..", "models", "example", "A2.ranges.json")

REQUIRED = ("layer_in", "layer_in_init", "z", "head_sum",
            "z_layer", "layer_in_layer")

def observe(sub, sets):

    obs = {}
    per_signal = {}
    for name in sorted(sets):
        one = {}
        float_model.run(sub, sets[name], observe=one)
        per_signal[name] = one
        for k, v in one.items():
            if isinstance(v, list):
                lst = obs.setdefault(k, [])
                while len(lst) < len(v):
                    lst.append(0.0)
                for i, x in enumerate(v):
                    lst[i] = max(lst[i], x)
            else:
                obs[k] = max(obs.get(k, 0.0), v)
    return obs, per_signal

def sizing_set(wav_paths=()):

    sets, real = signals.calibration_set(wav_paths)
    sources = signals.at_level(sets, 0.0)
    if not sources:
        raise ValueError("no calibration material at 0 dBFS to normalise from")
    return ({name: signals.at_dbfs(sig, scales.SIZING_LEVEL_DBFS)
             for name, sig in sources.items()}, real)

def load(path):

    with open(path, "r", encoding="ascii") as f:
        doc = json.load(f)
    obs = doc["observed"]
    missing = [k for k in REQUIRED if k not in obs]
    if missing:
        raise ValueError("%s is missing %s" % (path, ", ".join(missing)))
    if doc.get("headroom") != scales.HEADROOM:
        raise ValueError("%s was measured at headroom %r, this tool uses %r"
                         % (path, doc.get("headroom"), scales.HEADROOM))
    return doc, obs

def save(path, obs, model_path, sources, real):
    doc = {
        "model": os.path.basename(model_path),
        "model_sha256": provenance.sha256_prefix(model_path),
        "sizing_level_dbfs": scales.SIZING_LEVEL_DBFS,
        "headroom": scales.HEADROOM,
        "resid_extra": scales.RESID_EXTRA,
        "real_material": bool(real),
        "sources": sorted(sources),
        "observed": obs,
    }
    with open(path, "w", encoding="ascii", newline="\n") as f:
        json.dump(doc, f, indent=1, sort_keys=True)
        f.write("\n")

def main():
    ap = argparse.ArgumentParser(
        description="Observe activation ranges for a reproducible A2 export.")
    ap.add_argument("model", help="path to the .nam container")
    ap.add_argument("--calibration-wav", nargs="+", default=[], metavar="WAV",
                    help="48 kHz mono WAVs to size the scales on. Without "
                         "these the synthetic surrogate is used, which is not "
                         "a basis for shipped weights.")
    ap.add_argument("-o", "--out", metavar="JSON",
                    help="write the frozen observation here")
    args = ap.parse_args()

    provenance.stamp(args.model, extra_files=args.calibration_wav)
    sub = parse.parse(args.model)[-1]

    sizing, real = sizing_set(args.calibration_wav)
    print("material    : %s (%d sources at %.1f dBFS)"
          % ("real" if real else "SYNTHETIC SURROGATE", len(sizing),
             scales.SIZING_LEVEL_DBFS))
    if not real:
        print("WARNING: no calibration audio given; these ranges must not be "
              "used for a release build.")

    obs, per_signal = observe(sub, sizing)

    print("\nglobal maxima over the calibration set")
    for k in ("layer_in", "z", "head_sum", "y"):
        print("  %-9s %12.4f  (needs %2d integer bits)" % (
            k, obs[k], int(np.ceil(np.log2(obs[k]))) if obs[k] > 0 else 0))

    print("\nwhich signal drives each maximum")
    for k in ("layer_in", "z", "head_sum", "y"):
        worst = max(per_signal, key=lambda n: per_signal[n].get(k, 0.0))
        print("  %-9s %-28s %.4f" % (k, worst, per_signal[worst][k]))

    zl = obs["z_layer"]
    ll = obs["layer_in_layer"]
    print("\nper-layer maxima")
    print("  %-5s %12s %12s" % ("layer", "z", "layer_in"))
    for i, (a, b) in enumerate(zip(zl, ll)):
        print("  %-5d %12.4f %12.4f" % (i, a, b))

    zmax, zmin = max(zl), min(v for v in zl if v > 0)
    lmax, lmin = max(ll), min(v for v in ll if v > 0)
    print("\nspread across layers (this decides global vs per-layer scaling)")
    print("  z        max/min = %.1f  (%.1f bits)" % (zmax / zmin, np.log2(zmax / zmin)))
    print("  layer_in max/min = %.1f  (%.1f bits)" % (lmax / lmin, np.log2(lmax / lmin)))

    if args.out:
        save(args.out, obs, args.model, sizing, real)
        print("\nwrote %s" % args.out)
    return 0

if __name__ == "__main__":
    sys.exit(main())
