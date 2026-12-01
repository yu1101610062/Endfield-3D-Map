"""Read scene-owned navigation and authored map layers from a local Endfield installation."""

from __future__ import annotations
from collections import defaultdict
from functools import lru_cache
from threading import RLock

import base64
import json
import math
import os
from dataclasses import dataclass
from pathlib import Path
import re
import struct
import subprocess
import sys

import brotli
import UnityPy
from PIL import Image

if __package__:
    from .archive_source import chacha20_apply, parse_blc_index, decode_surf_tile_id, parse_spark_buffer
else:
    from archive_source import chacha20_apply, parse_blc_index, decode_surf_tile_id, parse_spark_buffer

_MODULE_DIR = Path(__file__).resolve().parent
DEFAULT_GAME = Path(os.environ.get("ENDFIELD_GAME_ROOT", str(Path.cwd())))


def _reader_path() -> Path:
    roots = [_MODULE_DIR, Path(sys.executable).resolve().parent]
    bundle_dir = getattr(sys, "_MEIPASS", None)
    if bundle_dir:
        roots.insert(0, Path(bundle_dir))
    paths = [root / "resources/map-reader/Reader.exe" for root in roots]
    paths.append(_MODULE_DIR / "build/map-reader/Reader.exe")
    for path in paths:
        if path.is_file():
            return path
    raise FileNotFoundError("Missing map reader: resources/map-reader/Reader.exe")


SCENE = "map01_lv003"
UI_DIR = "Data/Json/UILevelMapLoadConfig/"
LEVEL_DIR = "Data/Json/LevelConfig/"
MANIFEST = "Data/Bundles/Windows/manifest.hgmmap"
CONFIG = f"{UI_DIR}{SCENE}.json"
LEVEL = f"{LEVEL_DIR}{SCENE}.json"
POINT = struct.Struct("<3f")
POLY = struct.Struct("<12HII")
HEADER = struct.Struct("<11i7f")
Point = tuple[float, float, float]


class MapDataUnavailable(ValueError):
    """The installed assets have no usable map for the requested scene."""


@dataclass
class SceneMap:
    resource_version: int
    config: dict
    grids: set[tuple[int, int]]
    chunk_count: int
    tile_count: int
    faces: list[tuple[Point, ...]]
    face_areas: list[int]
    triangles: list[tuple[Point, Point, Point]]
    ui_assets: dict[str, str]
    scene_id: str
    display_name: str
    tier_names: dict[int, str]
    has_plan: bool
    warnings: tuple[str, ...] = ()
    geometry_kind: str = "navigation"
    # Authored points are loaded from the same installation as this map. They
    # are not bundled assets and do not imply that an interaction is unlocked.
    mechanisms: tuple = ()

    def map_uv(self, x: float, z: float) -> tuple[float, float]:
        """Texture coordinates with v=0 at the top of the displayed floor plan."""
        if not self.has_plan:
            raise MapDataUnavailable(f"{self.scene_id} has no native floor plan")
        basic = self.config["basic"]
        lo, hi = basic["worldRectLeftBottom"], basic["worldRectRightTop"]
        if basic.get("needInverseXZ"):
            # O.M.V. 帝江号: the native plan's axes are world +Z and world -X.
            # Verified by aligning its base01_lv001 navigation and map artwork.
            x, z = z, -x
        return (x - lo["x"]) / (hi["x"] - lo["x"]), (hi["y"] - z) / (hi["y"] - lo["y"])

    def map_xz(self, u: float, v: float) -> tuple[float, float]:
        """Convert normalized native texture coordinates back to the game world."""
        if not self.has_plan:
            raise MapDataUnavailable(f"{self.scene_id} has no native floor plan")
        basic = self.config["basic"]
        lo, hi = basic["worldRectLeftBottom"], basic["worldRectRightTop"]
        a = lo["x"] + u * (hi["x"] - lo["x"])
        b = hi["y"] - v * (hi["y"] - lo["y"])
        return (-b, a) if basic.get("needInverseXZ") else (a, b)


QuarryMap = SceneMap


def _indexes(data_dir):
    """The persistent catalog overrides the streaming catalog of the same group."""
    indexes = {}
    for scope in ("StreamingAssets", "Persistent"):
        for index in (data_dir / scope / "VFS").glob("*/*.blc"):
            indexes[index.stem] = index
    return indexes


def _version(index):
    with index.open("rb") as stream:
        prefix = stream.read(20)
    if len(prefix) != 20:
        raise ValueError(f"Truncated VFS catalog {index.name}")
    first, second = struct.unpack("<ii", chacha20_apply(prefix[12:], prefix[:12]))
    return second if first < 11 else first


@dataclass(frozen=True)
class _File:
    chunk: Path
    offset: int
    size: int
    iv: int | None

    def read(self):
        with self.chunk.open("rb") as stream:
            stream.seek(self.offset)
            payload = stream.read(self.size)
        if len(payload) != self.size:
            raise ValueError(f"Truncated installed asset in {self.chunk.name}")
        if self.iv is not None:
            return chacha20_apply(payload, struct.pack("<iq", 3, self.iv))
        return payload


def _select_files(data_dir, index, select):
    group = index.stem
    for filename, entries in parse_blc_index(index):
        selected = [entry for entry in entries if select(entry["name"])]
        if not selected:
            continue
        paths = [data_dir / scope / "VFS" / group / filename for scope in ("Persistent", "StreamingAssets")]
        chunk = next((p for p in paths if p.is_file()), paths[0])
        for entry in selected:
            yield entry["name"], _File(chunk, entry["offset"], entry["length"],
                                       entry["iv_seed"] if entry["encrypt"] else None)


def _group_assets(data_dir: Path, group: str, names: set[str]) -> tuple[int, dict[str, bytes]]:
    index = _indexes(data_dir).get(group)
    if index is None:
        raise FileNotFoundError(f"Missing VFS catalog group {group}")
    result = {name: entry.read() for name, entry in _select_files(data_dir, index, names.__contains__)}
    if result.keys() != names:
        raise ValueError(f"Missing {len(names - result.keys())} requested resources in {group}")
    return _version(index), result


def _level_info(payload: bytes):
    # Binary LevelConfig header, followed by data-path references and m_levelGrids.
    if len(payload) < 37 or payload[:2] != b"\x12\x03" or payload[28] not in (0, 1):
        raise ValueError("Unsupported installed LevelConfig layout")
    offset = 33 + 8 * struct.unpack_from("<I", payload, 29)[0]
    if offset + 4 > len(payload):
        raise ValueError("Invalid LevelConfig path count")
    count = struct.unpack_from("<I", payload, offset)[0]
    end = offset + 4 + count * 8
    if end > len(payload):
        raise ValueError("Invalid level grid array")
    grids = set(struct.iter_unpack("<ii", payload[offset+4:end]))
    if len(grids) != count:
        raise ValueError("Duplicate level grid")
    return bool(payload[28]), grids


def _manifest_index(payload: bytes):
    """Catalog every base navigation chunk and UI plan asset in the native manifest."""
    raw = brotli.decompress(payload)
    def u32(i):
        return struct.unpack_from("<I", raw, i)[0]

    cursor = 8 + 2 * u32(4)
    if u32(0) != 0xff11ff11 or u32(cursor) != 0xf1f2f3f4:
        raise ValueError("Unknown bundle manifest layout")
    cursor += 4
    for _ in range(2):
        cursor += 4 + 2 * u32(cursor)
    sections = []
    for _ in range(4):
        end = cursor + 4 + u32(cursor)
        sections.append((cursor + 4, end))
        cursor = end
    assets, _, bundles, strings = sections
    bundle_count = u32(bundles[0])
    bundle_stride = (bundles[1] - bundles[0] - 4) // bundle_count

    def text_at(index, compressed=False):
        p = strings[0] + index
        data = raw[p+4:p+4+u32(p)]
        return (brotli.decompress(data) if compressed else data).decode("utf-16le")

    nav = defaultdict(dict)
    partitions = defaultdict(lambda: defaultdict(dict))
    ui = defaultdict(list)
    chunk_path = re.compile(r"^assets/beyond/dynamicassets/scenes/pc/([^/]+)/navmeshchunks/(?:(\d+)_)?(\d+)_navmeshchunkdata\.asset$")
    count = u32(assets[0])
    start = assets[0] + 4 + count * 8
    stride = (assets[1] - start) // count
    for row in range(start, assets[1], stride):
        path = text_at(u32(row+8), compressed=True)
        match = chunk_path.fullmatch(path) if "/navmeshchunks/" in path else None
        if not match and "/levelmap/" not in path:
            continue
        bundle = bundles[0] + 4 + u32(row+12)*bundle_stride
        filename = "Data/Bundles/Windows/" + text_at(u32(bundle+4))
        if match:
            world, partition, tile = match.groups()
            coord = decode_surf_tile_id(int(tile))
            destination = nav[world] if partition is None else partitions[world][int(partition)]
            if coord in destination:
                raise ValueError(f"Duplicate navigation coordinate in {world}")
            destination[coord] = filename
        else:
            parts = path.rsplit("/", 3)
            if len(parts) == 4 and parts[1] in {"levelmapchunks", "levelmaptiers", "levelmapmists"}:
                ui[(parts[1], parts[3].removesuffix(".png"))].append((path, filename))
    return nav, partitions, ui


def _unpack_bundles(bundles):
    reader = _reader_path()
    input_lines = b"".join(base64.b64encode(data) + b"\n" for data in bundles)
    result = subprocess.run(
        [str(reader), "--stdio"], cwd=reader.parent,
        input=input_lines, capture_output=True, timeout=90, check=False,
        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
    )
    if result.returncode:
        raise RuntimeError(result.stderr.decode("utf-8", "replace")[-2000:])
    lines = result.stdout.splitlines()
    if len(lines) != input_lines.count(b"\n"):
        raise RuntimeError("Reader returned an unexpected number of bundle records")
    for line in lines:
        files = json.loads(line)
        env = UnityPy.Environment()
        for name, value in files.items():
            env.load_file(base64.b64decode(value, validate=True), name=name)
        yield env


def _append_tile(tile, origin, faces, areas, triangles):
    magic, version, _, _, layer, n, nv, nd, extra, nt, nodes, *_ = HEADER.unpack_from(tile)
    p = HEADER.size + nv * POINT.size
    details = p + n * POLY.size
    e = details + nd * 12
    t = e + extra * POINT.size
    if magic != int.from_bytes(b"VAND", "little") or version != 16 or layer or n != nd:
        raise ValueError("Unsupported navigation tile")
    if len(tile) != t + nt * 8 + nodes * 16:
        raise ValueError("Invalid navigation tile length")

    def world_vertices(buf):
        return [tuple(v[i]+origin[i] for i in range(3)) for v in struct.iter_unpack("<3f", buf)]
    corners = world_vertices(tile[HEADER.size:p])
    extra_vertices = world_vertices(tile[e:t])
    for i in range(n):
        poly = POLY.unpack_from(tile, p + i*POLY.size)
        corner_count = poly[13] & 255
        area = poly[13] >> 8
        if not 3 <= corner_count <= 6 or poly[12] != 1 << area:
            raise ValueError("Invalid navigation polygon")
        face = tuple(corners[j] for j in poly[:corner_count])
        faces.append(face)
        areas.append(area)
        vb, tb, xn, tn = struct.unpack_from("<IIHH", tile, details+i*12)
        if vb+xn > extra or tb+tn > nt or tn < 1:
            raise ValueError("Invalid navigation detail range")
        vertices = face + tuple(extra_vertices[vb:vb+xn])
        for a,b,c,_ in struct.iter_unpack("<4H", tile[t+tb*8:t+(tb+tn)*8]):
            triangles.append((vertices[a], vertices[b], vertices[c]))


@dataclass
class _Installation:
    version: int
    levels: dict
    configs: dict
    names: dict
    tier_labels: dict
    nav: dict
    partitions: dict
    artwork: dict
    files: dict
    shared_worlds: set


def _artwork(config, manifest):
    categories = {
        "levelmapchunks": set(config.get("lowChunks", {})) | set(config.get("mediumChunks", {})) | set(config.get("highChunks", {})),
        "levelmaptiers": config.get("tierInfos", {}),
        "levelmapmists": config.get("mistInfos", {}),
    }
    result = {}
    for category, names in categories.items():
        for name in names:
            matches = manifest.get((category, name), ())
            if len(matches) == 1:
                path, bundle = matches[0]
                result[path] = bundle
    return result


def _labels(data_dir, configs):
    prefix = "Data/TableCfg/"
    wanted = {prefix + name + ".bytes" for name in ("TextTable", "LevelDescTable", "I18nTextTable_CN", "MapIdTable")}
    index = _indexes(data_dir).get("42A8FCA6")
    tables = dict(_select_files(data_dir, index, wanted.__contains__)) if index else {}
    def table(name):
        entry = tables.get(prefix + name + ".bytes")
        if entry is None or not entry.chunk.is_file():
            return {}
        try:
            return parse_spark_buffer(entry.read())[1]
        except (ValueError, struct.error):
            return {}
    translations = table("I18nTextTable_CN")
    descriptions = table("LevelDescTable")
    text_table = table("TextTable")
    def translate(entry):
        return translations.get(str(entry.get("id"))) or entry.get("text")
    names = {k: translate(v.get("showName", {})) or k for k, v in descriptions.items()}
    tiers = {scene: {int(t): translate(text_table.get(key, {})) or key
                     for t, key in cfg.get("tierNames", {}).items()} for scene, cfg in configs.items()}
    return names, tiers, set(table("MapIdTable"))


_catalog_lock = RLock()


def _installation(game_root=None):
    data = Path(game_root or DEFAULT_GAME).resolve() / "Endfield_Data"
    indexes = _indexes(data)
    signature = tuple((k, path, path.stat().st_mtime_ns, path.stat().st_size) for k, path in sorted(indexes.items()))
    with _catalog_lock:
        return _build_installation(data, signature)


@lru_cache(maxsize=1)
def _build_installation(data, signature):
    indexes = {name: path for name, path, *_ in signature}
    if "775A31D1" not in indexes or "1CDDBF1F" not in indexes:
        raise MapDataUnavailable("Missing installed map catalogs")
    index = indexes["775A31D1"]
    version = _version(index)
    configs, levels = {}, {}
    config_paths = lambda name: name.startswith((LEVEL_DIR, UI_DIR)) and name.endswith(".json")
    for name, entry in _select_files(data, index, config_paths):
        scene = Path(name).stem
        if name.startswith(LEVEL_DIR):
            try:
                levels[scene] = _level_info(entry.read())
            except (ValueError, struct.error):
                levels[scene] = None
        elif scene != "LoadListConfig":
            configs[scene] = json.loads(entry.read())
    manifest_version, contents = _group_assets(data, "1CDDBF1F", {MANIFEST})
    if manifest_version != version:
        raise ValueError("Inconsistent installed configuration and manifest versions")
    nav, partitions, ui = _manifest_index(contents.pop(MANIFEST))
    artwork = {scene: _artwork(cfg, ui) for scene, cfg in configs.items()}
    required = {name for rows in nav.values() for name in rows.values()}
    required.update(name for groups in partitions.values() for rows in groups.values() for name in rows.values())
    required.update(name for rows in artwork.values() for name in rows.values())
    files = {}
    for index in indexes.values():
        for name, entry in _select_files(data, index, required.__contains__):
            if not entry.chunk.is_file():
                continue
            if name not in files or index.stem == "7064D8E2":
                files[name] = entry
    names, tiers, worlds = _labels(data, configs)
    return _Installation(version, levels, configs, names, tiers, nav, partitions, artwork, files, worlds)


def list_scene_maps(game_root=None) -> dict[str, str]:
    """Return all named installed levels, including levels without an authored map."""
    install = _installation(game_root)
    return {s: install.names.get(s, s) for s in sorted(install.levels.keys() | install.configs.keys())}


def warm_map_catalog(game_root) -> int:
    """Read only the known installation's catalogs; share the normal keyed cache."""
    return _installation(game_root).version


def list_plan_scenes(game_root=None) -> dict[str, str]:
    """List scene floor plans whose selected tiles have installed bundle data."""
    install = _installation(game_root)
    return {s: install.names.get(s, s) for s in sorted(install.configs) if _scene_plan(install, s).has_plan}


def _scene_plan(install, scene):
    config = install.configs.get(scene, {})
    artwork = install.artwork.get(scene, {})
    rectangles = _plan_rectangles(config)
    available = {Path(path).stem for path, bundle in artwork.items() if bundle in install.files}
    has_plan = bool(rectangles) and rectangles.keys() <= available
    return SceneMap(install.version, config, set(), 0, 0, [], [], [], artwork, scene,
                    install.names.get(scene, scene), install.tier_labels.get(scene, {}), has_plan)


def load_scene_plan(game_root, scene_id) -> SceneMap:
    """Get the native plan metadata without opening navigation bundles."""
    plan = _scene_plan(_installation(game_root), scene_id)
    if not plan.has_plan:
        raise MapDataUnavailable(f"{scene_id} has no complete native floor plan")
    return plan


def _plan_rectangles(config, tier=None):
    for lod, key in (("h_", "highChunks"), ("m_", "mediumChunks"), ("l_", "lowChunks")):
        if tier is None:
            rects = config.get(key, {})
        else:
            rects = {k: v for k, v in config.get("tierInfos", {}).items()
                     if k.startswith(lod) and v.get("tierId") == tier}
        if rects:
            return rects
    return {}


def _check_cancelled(cancelled):
    if cancelled is not None and cancelled():
        raise InterruptedError("Scene changed during texture loading")


def _tile_images(install, mapping, names, *, cancelled=None):
    for start in range(0, len(names), 16):
        _check_cancelled(cancelled)
        batch = names[start:start+16]
        def read_batch():
            for name in batch:
                _check_cancelled(cancelled)
                yield install.files[mapping[name]].read()
            _check_cancelled(cancelled)
        envs = _unpack_bundles(read_batch())
        for name, env in zip(batch, envs, strict=True):
            _check_cancelled(cancelled)
            textures = [obj.read() for obj in env.objects if obj.type.name == "Texture2D"]
            if len(textures) > 1:
                textures = [t for t in textures if t.m_Name == name]
            if len(textures) != 1:
                raise MapDataUnavailable(f"Expected one installed texture for map tile {name}")
            _check_cancelled(cancelled)
            image = textures[0].image.convert("RGBA")
            _check_cancelled(cancelled)
            yield name, image


def _tile_mapping(scene_map, rectangles):
    return {Path(path).stem: bundle for path, bundle in scene_map.ui_assets.items() if Path(path).stem in rectangles}


def load_plan_patch(game_root, scene_map, tier, box_px, *, atlas_size=1500, cancelled=None) -> Image.Image:
    """Read tiles intersecting a half-open rectangle in a normalized square atlas.

    The result has the requested dimensions, with transparent pixels outside the
    map or authored floor. Only overlapping native tile bundles are opened.
    """
    _check_cancelled(cancelled)
    if not isinstance(atlas_size, int) or atlas_size <= 0:
        raise ValueError("atlas_size must be a positive integer")
    left, top, right, bottom = box_px
    if any(int(x) != x for x in box_px) or left >= right or top >= bottom:
        raise ValueError("box_px must have positive integer dimensions")
    left, top, right, bottom = map(int, box_px)
    patch = Image.new("RGBA", (right-left, bottom-top))
    install = _installation(game_root)
    if scene_map.resource_version != install.version:
        raise MapDataUnavailable("Map resources changed since the scene was loaded")
    if not scene_map.has_plan:
        raise MapDataUnavailable(f"{scene_map.scene_id} has no native floor plan")
    rects = _plan_rectangles(scene_map.config, tier)
    if tier is not None and not rects:
        raise MapDataUnavailable(f"{scene_map.scene_id} has no native tier {tier}")
    basic = scene_map.config["basic"]
    lo, hi = basic["worldRectLeftBottom"], basic["worldRectRightTop"]
    sx, sy = atlas_size/(hi["x"]-lo["x"]), atlas_size/(hi["y"]-lo["y"])
    boxes = {}
    for name, rect in rects.items():
        a, b = rect["worldLeftBottom"], rect["worldRightTop"]
        x0, y0 = round((a["x"]-lo["x"])*sx), round((hi["y"]-b["y"])*sy)
        x1, y1 = round((b["x"]-lo["x"])*sx), round((hi["y"]-a["y"])*sy)
        if max(x0, left) < min(x1, right) and max(y0, top) < min(y1, bottom):
            boxes[name] = x0, y0, x1, y1
    if boxes:
        mapping = _tile_mapping(scene_map, boxes)
        if mapping.keys() != boxes.keys() or any(n not in install.files for n in mapping.values()):
            raise MapDataUnavailable(f"{scene_map.scene_id} has incomplete intersecting tiles")
        for name, texture in _tile_images(install, mapping, list(boxes), cancelled=cancelled):
            _check_cancelled(cancelled)
            x0, y0, x1, y1 = boxes[name]
            tile = texture.resize((x1-x0, y1-y0), Image.Resampling.BOX)
            patch.paste(tile, (x0-left, y0-top))
    _check_cancelled(cancelled)
    return patch


def load_plan_image(game_root: Path | str | None = None, tier: int | None = None,
                    *, quarry: QuarryMap | None = None, cancelled=None) -> Image.Image:
    """Assemble the high-resolution surface or one native floor into a north-up RGBA image.

    Supply a previously loaded QuarryMap to reuse its manifest. A floor image is
    transparent outside that floor; it is registered to the same extent as the surface.
    """
    _check_cancelled(cancelled)
    install = _installation(game_root)
    _check_cancelled(cancelled)
    if quarry is None:
        quarry = _scene_plan(install, SCENE)
    if quarry.resource_version != install.version:
        raise MapDataUnavailable("Map resources changed since the scene was loaded")
    scene, config = quarry.scene_id, quarry.config
    rectangles = _plan_rectangles(config, tier)
    if not rectangles:
        raise MapDataUnavailable(f"{scene} has no native map tiles for tier {tier}")
    mapping = _tile_mapping(quarry, rectangles)
    if mapping.keys() != rectangles.keys() or any(n not in install.files for n in mapping.values()):
        raise MapDataUnavailable(f"{scene} has incomplete native map tiles for tier {tier}")
    names = sorted(mapping)
    lo = config["basic"]["worldRectLeftBottom"]
    hi = config["basic"]["worldRectRightTop"]
    canvas = None
    for name, image in _tile_images(install, mapping, names, cancelled=cancelled):
        _check_cancelled(cancelled)
        rect = rectangles[name]
        a, b = rect["worldLeftBottom"], rect["worldRightTop"]
        sx, sy = image.width / (b["x"] - a["x"]), image.height / (b["y"] - a["y"])
        canvas_size = round((hi["x"]-lo["x"])*sx), round((hi["y"]-lo["y"])*sy)
        if canvas is None:
            canvas = Image.new("RGBA", canvas_size)
        if canvas.size != canvas_size:
            raise ValueError("Inconsistent native UI map pixel scales")
        canvas.paste(image, (round((a["x"]-lo["x"])*sx), round((hi["y"]-b["y"])*sy)))
        _check_cancelled(cancelled)
    return canvas


def _navigation_sources(install, scene):
    info = install.levels.get(scene)
    if info is None:
        return set(), {}
    seamless, grids = info
    # Independent levels use the exact authored world; seamless levels use
    # their registered world plus only the local grids owned by this LevelConfig.
    world = scene.partition("_")[0] if seamless else scene
    if seamless and world not in install.shared_worlds:
        return grids, {}
    chunks = install.nav.get(world, {})
    return grids, {p: bundle for p, bundle in chunks.items() if (p[0]//128, p[1]//128) in grids}


def _chunk_environments(install, batch):
    # A single protected or unreadable bundle must not suppress unrelated
    # readable chunks. Reader rejects protected data and writes nothing for it.
    try:
        outputs = list(_unpack_bundles(install.files[name].read() for _, name in batch))
    except (OSError, ValueError, RuntimeError) as error:
        if len(batch) == 1:
            yield batch[0][0], None, str(error)
        else:
            mid = len(batch)//2
            yield from _chunk_environments(install, batch[:mid])
            yield from _chunk_environments(install, batch[mid:])
        return
    for (coord, _), env in zip(batch, outputs, strict=True):
        yield coord, env, None


def _chunk_geometry(env, coordinate):
    objects = [obj for obj in env.objects if obj.type.name == "NavMeshData"]
    if len(objects) != 1:
        raise ValueError("Expected one native navigation mesh")
    tree = objects[0].read_typetree()
    origin = tuple(tree["m_Position"][a] for a in "xyz")
    if tree["m_Rotation"] != dict(x=0.0, y=0.0, z=0.0, w=1.0):
        raise ValueError("Unsupported navigation chunk rotation")
    if any(not math.isclose(v, cell+25.6, abs_tol=.001) for v, cell in zip((origin[0], origin[2]), coordinate)):
        raise ValueError("Navigation ID and serialized origin disagree")
    faces, areas, triangles = [], [], []
    for tile in tree["m_NavMeshTiles"]:
        _append_tile(bytes(tile["m_MeshData"]), origin, faces, areas, triangles)
    return faces, areas, triangles, len(tree["m_NavMeshTiles"])


def _read_navigation(install, chunks, *, cancelled=None):
    entries = sorted((xy, name) for xy, name in chunks.items() if name in install.files)
    if entries:
        _reader_path()
    faces, areas, triangles = [], [], []
    chunk_count = tile_count = 0
    failed = len(chunks) - len(entries)
    first_error = ""
    for start in range(0, len(entries), 16):
        if cancelled is not None and cancelled():
            raise InterruptedError("Scene changed during navigation loading")
        for coord, env, error in _chunk_environments(install, entries[start:start+16]):
            if env is not None:
                try:
                    fs, ars, ts, count = _chunk_geometry(env, coord)
                except (ValueError, struct.error, IndexError) as exc:
                    error = str(exc)
                else:
                    faces.extend(fs)
                    areas.extend(ars)
                    triangles.extend(ts)
                    chunk_count += 1
                    tile_count += count
            if error:
                failed += 1
                first_error = first_error or error
    warnings = []
    if failed:
        warnings.append(f"{failed} navigation bundles unavailable: {first_error or 'missing data'}")
    return faces, areas, triangles, chunk_count, tile_count, warnings


def _disjoint_bounds(bounds, existing):
    left, top, right, bottom = bounds
    return all(right <= x0 or left >= x1 or bottom <= y0 or top >= y1 for x0, y0, x1, y1 in existing)


def _read_static_partitions(install, scene_id, grids, *, cancelled=None):
    # A prefixed bake can depend on the runtime state. Only use exact, independent
    # scenes and spatially disjoint bakes, and expose them as static alternatives.
    groups = install.partitions.get(scene_id, {})
    info = install.levels.get(scene_id)
    if not groups or not info or info[0]:
        return None
    bounds = []
    faces, areas, triangles = [], [], []
    chunks = tiles = 0
    for group in groups.values():
        owned = {xy: path for xy, path in group.items() if (xy[0]//128, xy[1]//128) in grids}
        fs, ars, ts, cnt, tile_count, warnings = _read_navigation(install, owned, cancelled=cancelled)
        if warnings:
            return None  # Unknown extents cannot establish disjointness.
        if not ts:
            continue
        bbox = (min(p[0] for tri in ts for p in tri), min(p[2] for tri in ts for p in tri),
                max(p[0] for tri in ts for p in tri), max(p[2] for tri in ts for p in tri))
        if not _disjoint_bounds(bbox, bounds):
            return None
        bounds.append(bbox)
        faces.extend(fs)
        areas.extend(ars)
        triangles.extend(ts)
        chunks += cnt
        tiles += tile_count
    if triangles:
        return faces, areas, triangles, chunks, tiles
    return None


def load_scene_map(game_root, scene_id: str, *, cancelled=None) -> SceneMap:
    install = _installation(game_root)
    if scene_id not in install.levels and scene_id not in install.configs:
        raise MapDataUnavailable(f"Unknown installed scene: {scene_id}")
    scene_map = _scene_plan(install, scene_id)
    grids, chunks = _navigation_sources(install, scene_id)
    faces, areas, triangles, chunk_count, tile_count, warnings = _read_navigation(install, chunks, cancelled=cancelled)
    if not faces and not warnings:
        partitions = _read_static_partitions(install, scene_id, grids, cancelled=cancelled)
        if partitions:
            faces, areas, triangles, chunk_count, tile_count = partitions
            scene_map.geometry_kind = "static_partitions"
            warnings.append("Static scene partitions; runtime activation is unknown")
    if not faces and not scene_map.has_plan:
        reason = warnings[0] if warnings else "no native floor plan or scene-owned navigation geometry"
        raise MapDataUnavailable(f"{scene_id}: {reason}")
    scene_map.grids, scene_map.chunk_count, scene_map.tile_count = grids, chunk_count, tile_count
    scene_map.faces, scene_map.face_areas, scene_map.triangles = faces, areas, triangles
    _check_cancelled(cancelled)
    try:
        if __package__:
            from .mechanism_source import load_scene_mechanisms
        else:
            from mechanism_source import load_scene_mechanisms
        mechanisms = load_scene_mechanisms(game_root or DEFAULT_GAME, scene_id)
        if mechanisms.resource_version != scene_map.resource_version:
            raise ValueError("Map and mechanism catalogs changed during scene loading")
        scene_map.mechanisms = mechanisms.markers
        warnings.extend(getattr(mechanisms, "warnings", ()))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, IndexError, struct.error) as exc:
        # An updated/missing optional table must never remove the usable map.
        warnings.append(f"Mechanism data unavailable: {exc}")
    _check_cancelled(cancelled)
    scene_map.warnings = tuple(warnings)
    return scene_map


def load_quarry_map(game_root=None) -> SceneMap:
    return load_scene_map(game_root, SCENE)


if __name__ == "__main__":
    result = load_quarry_map(sys.argv[1] if len(sys.argv) > 1 else None)
    bounds = [[fn(pt[i] for tri in result.triangles for pt in tri) for i in range(3)] for fn in (min, max)]
    print(json.dumps({
        "scene": SCENE, "resourceVersion": result.resource_version, "grids": len(result.grids),
        "chunks": result.chunk_count, "tiles": result.tile_count, "polygons": len(result.faces),
        "detailTriangles": len(result.triangles), "geometryBoundsXYZ": bounds,
        "uiAssets": len(result.ui_assets), "tiers": list(result.config["tierNames"]),
    }, indent=2))
