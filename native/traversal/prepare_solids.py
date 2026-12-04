"""Filter a decoded collision export into known base-scene solid geometry.

No target, route or actor coordinates are used. Unsupported flags, phase shapes
and unresolved mesh types remain unknown; their omission never proves clearance.
"""
import argparse
from collections import Counter
import json
from pathlib import Path

import numpy as np
from collision_policy import exclusion_reason

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("prefix", type=Path, help="decoded physics-window JSON/NPZ prefix")
parser.add_argument("scene")
parser.add_argument("version", type=int)
parser.add_argument("output", type=Path, help="solid export prefix")
args = parser.parse_args()
meta = json.loads(args.prefix.with_suffix(".json").read_text(encoding="utf-8-sig"))
with np.load(args.prefix.with_suffix(".npz"), allow_pickle=False) as source:
    triangles = np.asarray(source["triangles"], dtype="<f4")
    ids = np.asarray(source["ids"])
shapes = meta["shapes"]
if (triangles.shape != (meta["triangles"], 3, 3) or ids.shape != (len(triangles),)
        or ids.dtype.kind not in "ui" or not len(ids) or ids.min() < 0 or ids.max() >= len(shapes)
        or not np.isfinite(triangles).all()):
    raise ValueError("Invalid collision export")
keep = np.zeros(len(shapes), dtype=bool)
counts = Counter()
for i, shape in enumerate(shapes):
    reason = exclusion_reason(shape, args.version)
    if reason:
        counts[reason] += 1
    else:
        keep[i] = True
        counts["known_base_shapes"] += 1
triangles = triangles[keep[ids]]
if not len(triangles):
    raise ValueError("No known solids")
out = {"scene": args.scene, "version": args.version, "origin": meta["origin"],
       "radius": meta["radius"], "halfHeight": meta["halfHeight"],
       "triangles": len(triangles), "complete": False, "counts": dict(counts),
       "unresolved": meta.get("unresolved", []),
       "filter": "base _0_0, enabled/nontrigger; zero options or version-verified static box modifiers",
       "limitations": "No live activation or player-layer mask; omitted shapes are unknown space"}
np.savez(args.output.with_suffix(".npz"), triangles=triangles)
args.output.with_suffix(".json").write_text(json.dumps(out, indent=2), encoding="utf-8")
print(f"{len(triangles)} solid triangles; {dict(counts)}; incomplete collision coverage")
