"""Pack a local collision export. No character coordinates or route labels are required."""
import argparse
import json
import struct
from pathlib import Path

import numpy as np

parser = argparse.ArgumentParser()
parser.add_argument("prefix", type=Path, help="collision export, without .json / .npz")
parser.add_argument("scene")
parser.add_argument("version", type=int)
parser.add_argument("output", type=Path)
parser.add_argument("--caps", type=Path, help="optional prepare_caps.py output for this scene version")
parser.add_argument("--walls", type=Path, help="versioned polyline air walls")
parser.add_argument("--obstacles", type=Path, help="versioned solid collision export prefix")
args = parser.parse_args()
meta = json.loads(args.prefix.with_suffix(".json").read_text(encoding="utf-8-sig"))
with np.load(args.prefix.with_suffix(".npz"), allow_pickle=False) as archive:
    t = np.asarray(archive["triangles"], dtype="<f4")
if t.shape != (meta["triangles"], 3, 3) or not np.isfinite(t).all():
    raise ValueError("Invalid triangle export")
# Keep support surfaces only. Never mistake these for a complete obstruction or hazard map.
normal = np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0])
t = t[np.abs(normal[:, 1]) > .7 * np.linalg.norm(normal, axis=1)]
boxes = np.asarray([s["bounds"] for s in meta["shapes"]
                    if any(k in s["name"].lower() for k in ("container", "ironbox", "crate"))],
                   dtype="<f4").reshape(-1, 2, 3)
scene = args.scene.encode("ascii")
if len(scene) >= 64 or len(boxes) > 8192 or not 0 < len(t) <= 400000:
    raise ValueError("Window exceeds native limits")
extra = b""
if args.caps:
    export = json.loads(args.caps.read_text(encoding="utf-8"))
    if (export["scene"], export["version"]) != (args.scene, args.version):
        raise ValueError("Dynamic and static scene versions differ")
    caps = np.asarray([s["top"] for s in export["patches"]], dtype="<f4").reshape(-1, 3)
    delta = caps - meta["origin"]
    caps = caps[(np.hypot(delta[:, 0], delta[:, 2]) < meta["radius"] - .4)
                & (np.abs(delta[:, 1]) < meta["halfHeight"] - .4)]
    if len(caps) > 8192 or not np.isfinite(caps).all():
        raise ValueError("Invalid cap window")
    extra = struct.pack("<I", len(caps)) + caps.tobytes()
    print(f"{len(caps)} mushroom crowns")
magic = b"EFWALK02" if extra else b"EFWALK01"
if args.walls:
    export = json.loads(args.walls.read_text(encoding="utf-8"))
    if (export["scene"], export["version"]) != (args.scene, args.version):
        raise ValueError("Air wall and static scene versions differ")
    segments = []
    for w in export["walls"]:
        flags = int(bool(w["default"])) | (2 if w["check"] else 0)
        for a, b in zip(w["points"], w["points"][1:]):
            if not np.isfinite([*a, *b, *w["span"]]).all() or w["span"][0] > w["span"][1]:
                raise ValueError("Invalid air wall")
            segments.append(struct.pack("<6fII", *a, *b, *w["span"], w["id"], flags))
    if not 0 < len(segments) <= 65536:
        raise ValueError("Invalid air wall count")
    extra = (extra or struct.pack("<I", 0)) + struct.pack("<I", len(segments)) + b"".join(segments)
    magic = b"EFWALK03"
    print(f"{len(segments)} air wall segments")
header = struct.pack("<8s64sI5fII", magic, scene, args.version, *meta["origin"],
                     meta["radius"], meta["halfHeight"], len(boxes), len(t))
payload = header + boxes.tobytes() + t.tobytes() + extra
if args.obstacles:
    from pack_obstacles import attach
    payload = attach(payload, args.obstacles)
args.output.write_bytes(payload)
print(f"{len(boxes)} containers, {len(t)} support triangles, radius {meta['radius']}m")
