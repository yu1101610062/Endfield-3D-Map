"""Restore static boxes omitted by an older zero-option-only export.

Uses authored placement matrices and version-verified collider options. It does
not accept player, target, route or special-case map coordinates.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import numpy as np
from collision_policy import exclusion_reason

CUBE = np.array([[x, y, z] for x in (-1, 1) for y in (-1, 1) for z in (-1, 1)])
FACES = np.array([[0, 1, 3], [0, 3, 2], [4, 6, 7], [4, 7, 5],
                  [0, 4, 5], [0, 5, 1], [2, 3, 7], [2, 7, 6],
                  [0, 2, 6], [0, 6, 4], [1, 5, 7], [1, 7, 3]])


def restore(meta, records):
    center = np.array(meta["origin"], dtype=float)
    counts = Counter()
    seen = set()
    geometries, kept = [], []
    for shape in records:
        if shape["key"][2] != "box" or not shape["flags"]:
            continue
        reason = exclusion_reason(shape, meta["version"])
        if reason:
            counts[reason] += 1
            continue
        pos, matrix = np.asarray(shape["pos"]), np.asarray(shape["matrix"])
        if (pos.shape != (3,) or matrix.shape != (3, 3)
                or not np.isfinite(pos).all() or not np.isfinite(matrix).all()
                or np.abs(pos).max() >= 1e6 or np.abs(matrix).max() >= 2000
                or abs(np.linalg.det(matrix)) < 1e-10):
            raise ValueError("Invalid authored box transform")
        vertices = np.asarray(CUBE @ matrix.T + pos, dtype="<f4")
        lo, hi = vertices.min(0), vertices.max(0)
        gap = np.maximum(0, np.maximum(lo - center, center - hi))
        if gap[1] > meta["halfHeight"] or gap[0]**2 + gap[2]**2 > meta["radius"]**2:
            counts["outside_window"] += 1
            continue
        # Exact transformed geometry, independent of repeated chunk ownership.
        key = vertices.tobytes()
        if key in seen:
            counts["duplicate_boxes"] += 1
            continue
        seen.add(key)
        geometries.append(vertices[FACES])
        kept.append(dict(shape, bounds=[lo.tolist(), hi.tolist()]))
    return geometries, kept, dict(counts)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base", type=Path, help="existing zero-option solid JSON/NPZ prefix")
    parser.add_argument("placements", type=Path, help="previously excluded authored placements JSON")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    meta = json.loads(args.base.with_suffix(".json").read_text(encoding="utf-8-sig"))
    if meta.get("restored_static_boxes"):
        raise ValueError("Use the original solid export, not a previously restored export")
    with np.load(args.base.with_suffix(".npz"), allow_pickle=False) as data:
        original = np.asarray(data["triangles"], dtype="<f4")
    if original.shape != (meta["triangles"], 3, 3) or not np.isfinite(original).all():
        raise ValueError("Invalid base triangles")
    records = json.loads(args.placements.read_text(encoding="utf-8-sig"))
    geometry, shapes, counts = restore(meta, records)
    triangles = np.concatenate([original, *geometry]) if geometry else original
    result = {key: meta[key] for key in ("scene", "version", "origin", "radius", "halfHeight")}
    result.update(triangles=len(triangles), complete=False, base_triangles=len(original),
                  restored_static_boxes=shapes, restore_counts=counts,
                  limitations="Static base boxes only; unverified meshes/options, live activation and hazards remain unknown")
    np.savez(args.output.with_suffix(".npz"), triangles=triangles)
    args.output.with_suffix(".json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"Restored {len(shapes)} static boxes / {len(triangles)-len(original)} triangles; {counts}")


if __name__ == "__main__":
    main()
