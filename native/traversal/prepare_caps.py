"""Find standing patches in exported DynamicStreaming chunks and cooked Unity Mesh assets.

Input is local scene data only. No player poses, recordings, or route annotations.
"""
import argparse
import json
import re
import struct
from pathlib import Path

import numpy as np
import UnityPy


def uint(data, p):
    return struct.unpack_from("<I", data, p)[0]


def ref(data, p):
    return p + uint(data, p)


def field(data, table, index):
    vt = table - struct.unpack_from("<i", data, table)[0]
    if 4 + 2 * index >= struct.unpack_from("<H", data, vt)[0]:
        return None
    off = struct.unpack_from("<H", data, vt + 4 + 2 * index)[0]
    return table + off if off else None


def vector(data, table, index):
    p = ref(data, field(data, table, index))
    return [ref(data, p + 4 + 4 * i) for i in range(uint(data, p))]


def placements(data):
    for i, row in enumerate(vector(data, uint(data, 0), 5)):
        kind = field(data, row, 1)
        if not kind or data[kind] != 5:
            continue
        obj = ref(data, field(data, row, 3))
        keys = ref(data, field(data, obj, 3))
        values = vector(data, obj, 5)
        if len(values) != uint(data, keys):
            raise ValueError("Invalid component property count")
        props = {uint(data, keys + 4 + j * 4): v for j, v in enumerate(values)}
        # Single mesh with transform, separate from compound body records (0x09000000).
        if not {0x05000000, 0x05010000} <= props.keys():
            continue
        wrapper = ref(data, field(data, props[0x05000000], 0))
        raw = ref(data, field(data, wrapper, 0))
        if uint(data, raw) != 72:
            continue
        trs = struct.unpack_from("<7f3I3f5I", data, raw + 4)
        mesh = struct.unpack_from("<Q", data, props[0x05010000])[0]
        yield i, mesh, trs


def resolve_names(file, wanted):
    data = file.read_bytes()
    start, buckets = struct.unpack_from("<II", data)
    first = 8 + buckets * 8
    entries = np.frombuffer(data, "<u8", (start - first) // 8, first).reshape(-1, 2)
    names = {}
    for key, off in entries[np.isin(entries[:, 0], np.array(list(wanted), dtype="<u8"))]:
        p = start + int(off)
        path = data[p + 4:p + 4 + uint(data, p)].decode("utf-16le").lower()
        names[int(key)] = path.split("##")[-1]
    return names


def meshes(root):
    found = {}
    for path in root.rglob("*.bin"):
        if path.name != "0.bin" and not path.name.startswith("CAB-"):
            continue
        for obj in UnityPy.load(str(path)).objects:
            if obj.type.name != "Mesh":
                continue
            b = obj.get_raw_data()
            marker = b.find(b"NXS\x01MESH")
            if marker < 0:
                continue
            name = b[4:4 + uint(b, 0)].decode().lower()
            version, mode, fmt, nv, nf = struct.unpack_from("<5I", b, marker + 8)
            if (version, mode) != (15, 1) or fmt not in (6, 10):
                continue
            v = np.frombuffer(b, "<f4", 3 * nv, marker + 28).reshape(-1, 3)
            idx = np.frombuffer(b, "u1" if fmt == 6 else "<u2", 3 * nf, marker + 28 + nv * 12)
            tri = v[idx].reshape(-1, 3, 3).astype(float)
            if name in found and not np.array_equal(found[name], tri):
                raise ValueError("Conflicting meshes for " + name)
            found[name] = tri
    return found


def transform(tri, t):
    x, y, z, w = t[3:7]
    if abs(x*x + y*y + z*z + w*w - 1) > .001 or min(t[10:13]) <= 0:
        raise ValueError("Invalid placement")
    rot = np.array([[1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
                    [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
                    [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]])
    return (tri * t[10:13]) @ rot.T + t[:3]


def footprint(tri):
    # Nine downward rays must meet a gently inclined surface within one step of the crown.
    peak = tri.reshape(-1, 3)[tri[:, :, 1].argmax()]
    a, b, c = tri.transpose(1, 0, 2)
    u, v = b - a, c - a
    normal = np.cross(u, v)
    det = -normal[:, 1]
    good = np.abs(det) > .75 * np.linalg.norm(normal, axis=1)
    det = np.where(good, det, 1)
    heights = []
    for i in range(9):
        r = .35 if i else 0
        dx = peak[0] + r * np.cos(i * np.pi / 4) - a[:, 0]
        dz = peak[2] + r * np.sin(i * np.pi / 4) - a[:, 2]
        s = (dx * v[:, 2] - dz * v[:, 0]) / det
        t = (dz * u[:, 0] - dx * u[:, 2]) / det
        hit = good & (s >= -1e-6) & (t >= -1e-6) & (s + t <= 1.000001)
        if not hit.any():
            return None
        heights.append(float((a[:, 1] + s * u[:, 1] + t * v[:, 1])[hit].max()))
    if peak[1] - min(heights) > .18:
        return None
    return peak.tolist(), heights


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    for arg in ("decoded", "path_hash", "mesh_dir", "catalog", "output"):
        ap.add_argument(arg, type=Path)
    ap.add_argument("--scene", required=True)
    args = ap.parse_args()
    world, level = re.fullmatch(r"(map\d+)_lv(\d+)", args.scene).groups()
    catalog = json.loads(args.catalog.read_text(encoding="utf-8-sig"))
    prefix = f"Data/DynamicStreaming/PC/Scene/{world}/fb_streaming_{int(level):02}_"
    files = [Path(n).name for n in catalog["files"] if n.startswith(prefix)]
    if not files:
        raise ValueError("No dynamic chunks for this level")
    rows = [(name, *row) for name in files for row in placements((args.decoded / name).read_bytes())]
    names = resolve_names(args.path_hash, {row[2] for row in rows})
    library = meshes(args.mesh_dir)
    patches = []
    for chunk, index, key, trs in rows:
        name = names.get(key, "")
        if "amanita" not in name or not name.endswith("_um01"):
            continue
        patch = footprint(transform(library[name], trs))
        if patch:
            patches.append(dict(chunk=chunk, row=index, mesh=name, origin=trs[:3],
                                top=patch[0], heights=patch[1], layer=trs[-2]))
    result = dict(scene=args.scene, version=catalog["version"], chunks=len(files), patches=patches)
    args.output.write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"{len(files)} chunks, {len(rows)} single colliders, {len(patches)} supported crowns")


if __name__ == "__main__":
    main()
