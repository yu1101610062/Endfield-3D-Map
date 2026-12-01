"""Regression checks for scene ownership and coordinates. --audit reads every installed scene."""
import argparse
from collections import Counter
import json
from pathlib import Path
from types import SimpleNamespace
import sys
import unittest
from unittest.mock import patch

import map_source as maps


class SceneMapTests(unittest.TestCase):
    def test_mechanisms_share_the_selected_scene_and_failure_keeps_map(self):
        """A missing/updated optional table must not remove usable geometry."""
        scene = maps.SceneMap(9, {}, set(), 0, 0, [], [], [], {}, "scene-b", "", {}, True)
        install = SimpleNamespace(levels={"scene-b": None}, configs={})
        marker = SimpleNamespace(id="b", position=(1, 2, 3))
        with patch.object(maps, "_installation", return_value=install), \
             patch.object(maps, "_scene_plan", return_value=scene), \
             patch.object(maps, "_navigation_sources", return_value=(set(), {})), \
             patch.object(maps, "_read_navigation", return_value=([], [], [], 0, 0, ["no navigation"])), \
             patch("mechanism_source.load_scene_mechanisms", return_value=SimpleNamespace(markers=(marker,), warnings=(), resource_version=9)) as load:
            result = maps.load_scene_map(Path("installation"), "scene-b")
            self.assertEqual(result.mechanisms, (marker,))
            load.assert_called_once_with(Path("installation"), "scene-b")
            for failure in (ValueError, AttributeError, IndexError):
                with self.subTest(failure=failure.__name__):
                    load.side_effect = failure("unsupported table")
                    # Real calls create a fresh SceneMap even when an earlier load failed.
                    scene.mechanisms = ()
                    result = maps.load_scene_map(Path("installation"), "scene-b")
                    self.assertTrue(result.has_plan)
                    self.assertEqual(result.mechanisms, ())
                    self.assertIn("unsupported table", result.warnings[-1])

    def test_ownership_uses_grids_and_requires_a_registered_shared_world(self):
        catalog = SimpleNamespace(
            levels={"map01_lv003": (True, {(1, -1)}), "map01_other": (False, {(1, -1)})},
            shared_worlds={"map01"},
            nav={"map01": {(128, -64): "quarry", (64, -64): "neighbour"}},
        )
        self.assertEqual(maps._navigation_sources(catalog, "map01_lv003")[1], {(128, -64): "quarry"})
        self.assertEqual(maps._navigation_sources(catalog, "map01_other")[1], {})
        catalog.shared_worlds.clear()
        self.assertEqual(maps._navigation_sources(catalog, "map01_lv003")[1], {})

    def test_omv_axes_round_trip_at_an_authored_label(self):
        basic = {"worldRectLeftBottom": {"x": -256, "y": -256}, "worldRectRightTop": {"x": 256, "y": 256},
                 "needInverseXZ": True}
        scene = maps.SceneMap(1, {"basic": basic}, set(), 0, 0, [], [], [], {}, "base01_lv003", "", {}, True)
        x, z = -82.3040161, 18.7733459
        u, v = scene.map_uv(x, z)
        self.assertAlmostEqual(u, (256 + z) / 512)
        self.assertAlmostEqual(v, (256 + x) / 512)
        wx, wz = scene.map_xz(u, v)
        self.assertAlmostEqual(wx, x)
        self.assertAlmostEqual(wz, z)

    def test_static_partition_overlap_rejects_alternative_world_states(self):
        install = SimpleNamespace(levels={"scene": (False, {(0, 0)})},
                                  partitions={"scene": {1: {(0, 0): "a"}, 3: {(0, 0): "b"}}})
        def geometry(offset):
            tri = ((offset, 0, 0), (offset+2, 0, 1), (offset, 0, 2))
            return [tri], [0], [tri], 1, 1, []
        with patch.object(maps, "_read_navigation", side_effect=[geometry(0), geometry(1)]):
            self.assertIsNone(maps._read_static_partitions(install, "scene", {(0, 0)}))
        with patch.object(maps, "_read_navigation", side_effect=[geometry(0), geometry(3)]):
            self.assertEqual(len(maps._read_static_partitions(install, "scene", {(0, 0)})[2]), 2)

    @unittest.skipUnless((maps.DEFAULT_GAME / "Endfield_Data").is_dir(), "Local offline game is not installed")
    def test_installed_patch_reads_only_its_tile_and_preserves_registration(self):
        scene = maps.load_scene_plan(maps.DEFAULT_GAME, "map01_lv003")
        with patch.object(maps, "_tile_images", wraps=maps._tile_images) as reader:
            box = (310, 310, 356, 343)
            patch_image = maps.load_plan_patch(maps.DEFAULT_GAME, scene, None, box)
            self.assertEqual(len(reader.call_args.args[-1]), 1)
            off_map = maps.load_plan_patch(maps.DEFAULT_GAME, scene, None, (-60, -60, -2, -2))
            self.assertIsNone(off_map.getbbox())
            self.assertEqual(reader.call_count, 1)
        canvas = maps.load_plan_image(maps.DEFAULT_GAME, quarry=scene)
        resized = canvas.resize((1500, 1500), maps.Image.Resampling.BOX)
        self.assertEqual(patch_image.tobytes(), resized.crop(box).tobytes())


def audit(game_root, output):
    install = maps._installation(game_root)
    scenes = maps.list_scene_maps(game_root)
    result = {"resource_version": install.version, "total_level_configs": len(install.levels),
              "native_ui_configs": len(install.configs), "scenes": {}, "unexpected_errors": []}
    counts = Counter()
    for scene, name in scenes.items():
        record = {"name": name}
        result["scenes"][scene] = record
        grids, nav = maps._navigation_sources(install, scene)
        record.update(level_grids=len(grids), declared_base_chunks=len(nav))
        try:
            loaded = maps.load_scene_map(game_root, scene)
            if loaded.has_plan:
                image = maps.load_plan_image(game_root, quarry=loaded)
                if image.getbbox() is None:
                    raise ValueError("Transparent native surface artwork")
                record["surface_pixels"] = list(image.size)
                record["need_inverse_xz"] = loaded.config["basic"].get("needInverseXZ", False)
                image.close()
            floor_ids = []
            for tier in loaded.tier_names:
                image = maps.load_plan_image(game_root, tier, quarry=loaded)
                if image.getbbox() is None:
                    raise ValueError(f"Transparent native tier {tier}")
                image.close()
                floor_ids.append(tier)
            record.update(tier_ids=floor_ids, nav_chunks=loaded.chunk_count, nav_tiles=loaded.tile_count,
                          polygons=len(loaded.faces), triangles=len(loaded.triangles), warnings=list(loaded.warnings),
                          geometry_kind=(loaded.geometry_kind if loaded.faces else None))
            if loaded.geometry_kind == "static_partitions":
                counts["static_partition_scenes"] += 1
            if loaded.has_plan:
                kind = "plan_and_geometry" if loaded.faces else "plan_only"
            else:
                kind = "geometry_only"
            counts["surface_images"] += int(loaded.has_plan)
            counts["tier_images"] += len(floor_ids)
            del loaded
        except maps.MapDataUnavailable as exc:
            kind = "unavailable"
            record["reason"] = str(exc)
        except Exception as exc:
            kind = "error"
            record["reason"] = f"{type(exc).__name__}: {exc}"
            result["unexpected_errors"].append(scene)
        record["status"] = kind
        counts[kind] += 1
    result["totals"] = dict(counts)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(json.dumps(result["totals"]))
    return int(bool(result["unexpected_errors"]))


if __name__ == "__main__":
    if "--audit" in sys.argv:
        parser = argparse.ArgumentParser()
        parser.add_argument("--audit", type=Path, required=True)
        parser.add_argument("--game-root", type=Path, default=maps.DEFAULT_GAME)
        options = parser.parse_args()
        sys.exit(audit(options.game_root, options.audit))
    unittest.main()
