"""Attach version-bound, prefiltered solid collision triangles to a support cache.

The exporter must select physical base-scene shapes, not render meshes or trigger volumes.
This does not assert complete coverage or runtime activation of conditional geometry.
"""
import argparse
import json
import struct
from pathlib import Path

import numpy as np


def attach(data: bytes, prefix: Path) -> bytes:
    header = struct.Struct("<8s64sI5fII")
    if len(data) < header.size:
        raise ValueError("Truncated support header")
    magic, scene, version, *values = header.unpack_from(data)
    if magic not in (b"EFWALK01", b"EFWALK02", b"EFWALK03", b"EFWALK04"):
        raise ValueError("Unsupported support cache")
    boxes, triangles = values[-2:]
    if boxes > 8192 or not 0 < triangles <= 400000:
        raise ValueError("Invalid support counts")
    end = header.size + boxes * 24 + triangles * 36
    if end > len(data):
        raise ValueError("Truncated support mesh")
    support = data[header.size:end]

    def section(limit, width):
        nonlocal end
        start = end
        if end + 4 > len(data):
            raise ValueError("Truncated support section")
        count, = struct.unpack_from("<I", data, end)
        end += 4 + count * width
        if count > limit or end > len(data):
            raise ValueError("Invalid support section")
        return data[start:end]

    caps = section(8192, 12) if magic != b"EFWALK01" else struct.pack("<I", 0)
    walls = section(65536, 32) if magic in (b"EFWALK03", b"EFWALK04") else struct.pack("<I", 0)
    if magic == b"EFWALK04":
        if end + 24 > len(data):
            raise ValueError("Truncated old obstacle header")
        count, = struct.unpack_from("<I", data, end + 20)
        end += 24 + count * 36
    if end != len(data):
        raise ValueError("Unexpected cache length")

    meta = json.loads(prefix.with_suffix(".json").read_text(encoding="utf-8-sig"))
    if (meta["scene"], meta["version"]) != (scene.rstrip(b"\0").decode("ascii"), version):
        raise ValueError("Obstacle scene/resource version differs from support cache")
    with np.load(prefix.with_suffix(".npz"), allow_pickle=False) as archive:
        solids = np.asarray(archive["triangles"], dtype="<f4")
    bounds = [*meta["origin"], meta["radius"], meta["halfHeight"]]
    if (solids.shape != (meta["triangles"], 3, 3) or not 0 < len(solids) <= 6000000
            or not np.isfinite(solids).all() or np.abs(solids).max() >= 1e6
            or len(bounds) != 5 or not np.isfinite(bounds).all()
            or max(abs(v) for v in bounds[:3]) >= 1e6
            or not 0 < bounds[3] <= 2000 or not 0 < bounds[4] <= 2000):
        raise ValueError("Invalid obstacle export")
    obstacle_header = struct.pack("<5fI", *bounds, len(solids))
    return (b"EFWALK04" + data[8:header.size] + support + caps + walls
            + obstacle_header + solids.tobytes())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cache", type=Path)
    parser.add_argument("obstacles", type=Path, help="solid export prefix, without .json/.npz")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    result = attach(args.cache.read_bytes(), args.obstacles)
    args.output.write_bytes(result)
    print(f"Wrote {len(result)} bytes with static obstruction geometry")
