"""Scene-independent, read-only mechanism markers from the installed game's VFS.

The registry describes authored instances, not their live activation or unlock
state. No coordinates, per-level lists, inferred cable pairs, or game assets are
bundled with this module. Runtime observations can be merged by entity_id.
"""
from __future__ import annotations

from collections import Counter, defaultdict
from dataclasses import dataclass
from functools import lru_cache
import json
import math
from pathlib import Path
from threading import RLock

if __package__:
    from . import map_source as _maps
else:
    import map_source as _maps

Point = tuple[float, float, float]
_ROOT = "Data/Json/GameplayConfig/"
_REGISTRY = _ROOT + "WorldEntityRegistry.json"
_LEVELS = _ROOT + "LevelBasicInfoTable.json"
_MARKS = _ROOT + "LevelMapMark.json"
_TRACK = "Data/TableCfg/TrackMapPointTable.bytes"
_LOCK = RLock()


@dataclass(frozen=True)
class MechanismTarget:
    scene_id: str
    position: Point | None = None
    entity_id: str | None = None
    condition: str = ""


@dataclass(frozen=True)
class Mechanism:
    id: str
    kind: str
    label: str
    position: Point
    template_id: str = ""
    entity_id: str | None = None
    rotation: Point | None = None
    tier_index: int | None = None
    targets: tuple[MechanismTarget, ...] = ()
    segments: tuple[tuple[Point, Point], ...] = ()
    source: str = ""
    state: str = "unknown"


@dataclass(frozen=True)
class SceneMechanisms:
    scene_id: str
    markers: tuple[Mechanism, ...]
    resource_version: int
    warnings: tuple[str, ...] = ()

    @property
    def counts(self) -> dict[str, int]:
        return dict(Counter(item.kind for item in self.markers))


@dataclass(frozen=True)
class _Catalog:
    scenes: dict[str, tuple[Mechanism, ...]]
    resource_version: int
    warnings: tuple[str, ...]
    stats: dict


def classify_template(template_id: str) -> tuple[str, str] | None:
    """Semantic template-family rules; new maps need no new coordinates/rules.

    Unknown interactive families remain visible as generic devices. Collectibles,
    loot, narrative props, dummy entities and scenery are explicitly excluded.
    This classification labels a device, not whether its route is usable now.
    """
    name = template_id.lower()
    if not name or name == "spaceship_guest_modle":
        return None
    if name.startswith(("int_doodad_", "int_collection_", "int_trchest_",
                        "int_drop_", "int_narrative_", "int_trigger_dnarrative_",
                        "int_footprint_", "int_scannable_", "int_snapshot_",
                        "int_modelonly", "int_model_", "int_empty", "int_goldcoin", "int_narratvie_",
                        "int_woodenbox_", "int_weekraid_ore_", "int_weekraid_bosstreasure",
                        "int_battle_common", "int_invisible_collider", "int_hidden_mark", "int_mazemarker",
                        "int_mission_beacon", "int_abilityentity_spawn", "int_trigger_volume_monster",
                        "int_monster_heart", "int_small_butterfly", "int_stain", "int_fac_travel_pole",
                        "int_system_inn_", "int_system_snapshot", "int_system_gender_change",
                        "int_vending_machine_", "int_option_proxy", "int_event_trigger", "int_checkpoint",
                        "int_activity_snap_shot", "int_system_simulation_training")):
        return None
    if "collection_coin" in name or "navbake" in name or name.endswith("_empty_effect"):
        return None
    if name.startswith("int_shards_") and any(s in name for s in ("box", "wooden")):
        return None
    if name.startswith("int_system_spaceship_") and not any(s in name for s in ("door", "portal")):
        return None
    if any(s in name for s in ("rope_port", "travel_pole", "zipline", "cableway")):
        return "rope", "缆绳／滑索"
    # The installed tutorial describes these as generators of walkable fungal
    # rainbow bridges, not jump pads. Mark the device; no bridge span is guessed.
    if "rainbow_mushroom" in name:
        return "bridge", "彩虹桥机关"
    if "painting_scroll" in name:
        return "puzzle", "画卷造路入口"
    if any(s in name for s in ("jumpmachine", "jump_mushroom")):
        return "jump", "弹射／跳跃"
    if any(s in name for s in ("lifter", "elevator", "forklift")):
        return "lift", "升降装置"
    if any(s in name for s in ("bridge", "gantry", "crane")):
        return "bridge", "桥梁／吊装"
    if any(s in name for s in ("platform", "movingplat", "stageboard", "raft", "kite_station",
                              "kite_platform", "seesaw", "telescopic", "water_volume_floater",
                              "moving_cube", "move_bamboo", "anim_floor")):
        return "platform", "移动平台"
    if any(s in name for s in ("portal", "campfire", "dungeon_exit", "dungeon_entry",
                              "blackbox_entry", "dungeon_spot", "week_raid_entry", "dungeon_battle_entry")):
        return "portal", "传送／出入口"
    if any(s in name for s in ("door", "window_wuling")):
        return "door", "门／通道"
    if any(s in name for s in ("switch", "button", "terminal", "controller", "pressure_board",
                              "pressureboard", "trigger_button", "controlled_swich")):
        return "switch", "开关／控制器"
    if any(s in name for s in ("breakfloor", "unstable", "trap", "fence", "wall", "obstaclerock",
                              "explosion", "explosive", "bomb", "laser", "fire_wall", "steam_blocker",
                              "destructible", "erosion", "rolling_stone")):
        return "obstacle", "障碍／环境机关"
    if any(s in name for s in ("puzzle", "rune_", "painting", "lock", "spore_mushroom",
                              "drawing", "water_volume", "waterwheel", "water_hydrant",
                              "water_gun", "waterdrone", "purification", "aether_", "repair_", "fixable_",
                              "kickable", "for_box_game", "matrix_", "maze_", "spot_difference",
                              "swordlight", "hydrant", "electric", "new_e_virtual", "leader_butterfly")):
        return "puzzle", "解谜装置"
    return "device", "交互装置"


def _point(value) -> Point | None:
    if not isinstance(value, dict):
        return None
    try:
        result = tuple(float(value[axis]) for axis in "xyz")
    except (KeyError, TypeError, ValueError, OverflowError):
        return None
    return result if all(math.isfinite(n) for n in result) else None


def _numeric_scene(entity_id, scene_names: dict[int, str]) -> str | None:
    try:
        return scene_names.get(int(entity_id) // 100_000_000)
    except (ValueError, TypeError):
        return None


def _build_catalog(levels, registry, map_marks, track, version: int, warnings=()) -> _Catalog:
    """Pure parser, also used by fixture tests and the installation audit."""
    for name, table in (("level IDs", levels), ("world registry", registry),
                        ("map marks", map_marks), ("cross-region transitions", track)):
        if not isinstance(table, dict):
            raise ValueError(f"Invalid installed mechanism {name} table")
    if any(not isinstance(row, dict) or not isinstance(row.get("idNum"), int) for row in levels.values()):
        raise ValueError("Invalid installed mechanism level ID record")
    if any(not isinstance(row, dict) for row in track.values()):
        raise ValueError("Invalid installed mechanism cross-region transition record")
    if not isinstance(registry.get("worldEntityBriefInfos", {}), dict):
        raise ValueError("Invalid installed world entity record container")
    if any(not isinstance(row, dict) for row in registry.get("worldEntityBriefInfos", {}).values()):
        raise ValueError("Invalid installed world entity record")
    for key in ("m_scriptEntityIdList", "m_scriptEntityBriefInfo"):
        rows = registry.get(key, [])
        if not isinstance(rows, list) or any(not isinstance(row, dict) for row in rows):
            raise ValueError(f"Invalid installed mechanism {key} array")
    scenes: dict[str, list[Mechanism]] = {str(key): [] for key in levels}
    scene_names = {int(row["idNum"]): str(row.get("id") or key) for key, row in levels.items()}
    floors: dict[tuple[str, str], set[int]] = defaultdict(set)
    for group_id, marks in map_marks.items():
        if not isinstance(marks, list):
            raise ValueError("Invalid installed mechanism map mark group")
        scene = _numeric_scene(group_id, scene_names)
        if not scene:
            continue
        for mark in marks:
            if not isinstance(mark, dict):
                raise ValueError("Invalid installed mechanism map mark record")
            basic = mark.get("basicData", {})
            visibility = mark.get("visibilityData") or {}
            if not isinstance(basic, dict) or not isinstance(visibility, dict):
                raise ValueError("Invalid installed mechanism map mark details")
            # tierIndex=0 without a tierMap is the default ground-map value,
            # not an authored floor assignment.
            if not basic.get("tierMap"):
                continue
            tier = basic.get("tierIndex")
            if not isinstance(tier, int):
                continue
            entity_id = visibility.get("entityId")
            entity_id = entity_id or basic.get("markInstId")
            if entity_id is not None:
                floors[scene, str(entity_id)].add(tier)

    stats = Counter()
    templates: dict[str, set[str]] = defaultdict(set)
    seen: set[str] = set()

    def add(identifier, row, *, script_id=None, slot=None):
        stats["registry_records"] += 1
        if row.get("entityType") != 32:
            return
        stats["interactive_records"] += 1
        template = str(row.get("detailId") or "")
        category = classify_template(template)
        if category is None:
            stats["excluded_interactives"] += 1
            return
        scene = _numeric_scene(script_id if script_id is not None else identifier, scene_names)
        position = _point(row.get("position"))
        if scene is None or position is None:
            stats["invalid_records"] += 1
            return
        is_script = script_id is not None
        uid = f"script:{script_id}:{slot}" if is_script else f"entity:{identifier}"
        if uid in seen:
            stats["duplicate_records"] += 1
            return
        seen.add(uid)
        tier_values = floors.get((scene, str(identifier)), set()) if not is_script else set()
        kind, label = category
        item = Mechanism(
            id=uid, kind=kind, label=label, position=position,
            template_id=template, entity_id=None if is_script else str(identifier),
            rotation=_point(row.get("rotation")),
            tier_index=next(iter(tier_values)) if len(tier_values) == 1 else None,
            source=_REGISTRY + ("#m_scriptEntityBriefInfo" if is_script else "#worldEntityBriefInfos"),
        )
        scenes[scene].append(item)
        templates[kind].add(template)
        stats["script_mechanisms" if is_script else "fixed_mechanisms"] += 1

    for identifier, row in registry.get("worldEntityBriefInfos", {}).items():
        add(identifier, row)
    ids = registry.get("m_scriptEntityIdList", [])
    records = registry.get("m_scriptEntityBriefInfo", [])
    warning_list = list(warnings)
    if len(ids) != len(records):
        warning_list.append("Script entity ID and position arrays differ in length; omitted script markers")
    else:
        for identifier, row in zip(ids, records):
            script_id, slot = identifier.get("scriptIdGlobal"), identifier.get("slotId")
            if script_id is not None and slot is not None:
                add(None, row, script_id=script_id, slot=slot)

    for key, row in track.items():
        scene, destination = row.get("start"), row.get("end")
        position = _point(row.get("pos"))
        if scene not in scenes or destination not in scenes or position is None:
            continue
        scenes[scene].append(Mechanism(
            id=f"exit:{key}", kind="exit", label="跨区通道", position=position,
            targets=(MechanismTarget(scene_id=destination, condition=str(row.get("quest") or "")),),
            source=_TRACK,
        ))
        stats["cross_region_exits"] += 1
    result = {key: tuple(value) for key, value in scenes.items()}
    stats["known_scenes"] = len(result)
    stats["scenes_with_markers"] = sum(bool(value) for value in result.values())
    stats["total_markers"] = sum(len(value) for value in result.values())
    report = dict(stats)
    report["kind_counts"] = dict(Counter(m.kind for rows in result.values() for m in rows))
    report["template_counts"] = {key: len(value) for key, value in templates.items()}
    report["templates"] = {key: sorted(value) for key, value in templates.items()}
    report["per_scene"] = {key: len(value) for key, value in result.items()}
    return _Catalog(result, version, tuple(warning_list), report)


@lru_cache(maxsize=2)
def _read_catalog(data_dir: str, signature: tuple) -> _Catalog:
    root = Path(data_dir)
    indexes = _maps._indexes(root)
    config_index = indexes.get("775A31D1")
    if config_index is None:
        raise ValueError("Missing installed gameplay configuration catalog")
    names = {_REGISTRY, _LEVELS, _MARKS}
    assets = {name: json.loads(entry.read()) for name, entry in
              _maps._select_files(root, config_index, names.__contains__)}
    if _REGISTRY not in assets or _LEVELS not in assets:
        raise ValueError("Installed game does not expose its world entity registry and level IDs")
    warnings = []
    if _MARKS not in assets:
        warnings.append("Native mechanism floor annotations are unavailable")
    track = {}
    table_index = indexes.get("42A8FCA6")
    if table_index:
        for _, entry in _maps._select_files(root, table_index, lambda name: name == _TRACK):
            _, track = _maps.parse_spark_buffer(entry.read())
    if not track:
        warnings.append("Native cross-region transition table is unavailable")
    return _build_catalog(assets[_LEVELS], assets[_REGISTRY], assets.get(_MARKS, {}), track,
                          _maps._version(config_index), warnings)


def _catalog(game_root: Path | str) -> _Catalog:
    root = Path(game_root).resolve()
    data = root if root.name == "Endfield_Data" else root / "Endfield_Data"
    indexes = _maps._indexes(data)
    signature = tuple((str(index), index.stat().st_size, index.stat().st_mtime_ns)
                      for group, index in sorted(indexes.items())
                      if group in ("775A31D1", "42A8FCA6"))
    # Avoid duplicate cold parsing if two background scene requests arrive together.
    with _LOCK:
        return _read_catalog(str(data), signature)


def load_scene_mechanisms(game_root: Path | str, scene_id: str) -> SceneMechanisms:
    catalog = _catalog(game_root)
    warnings = catalog.warnings
    if scene_id not in catalog.scenes:
        warnings += (f"No installed mechanism registry for scene {scene_id}",)
    return SceneMechanisms(scene_id, catalog.scenes.get(scene_id, ()), catalog.resource_version, warnings)


def mechanism_catalog_report(game_root: Path | str) -> dict:
    """Auditable counts, including unclassified fallback template IDs."""
    catalog = _catalog(game_root)
    return {"resource_version": catalog.resource_version, "warnings": list(catalog.warnings),
            **catalog.stats}
