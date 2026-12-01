"""Progressive loading and memory-cache lifecycle without touching a game process."""
from dataclasses import replace
from pathlib import Path
from threading import Event
import time
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from PIL import Image

from map_source import MapDataUnavailable, SceneMap, _read_navigation, _tile_images, load_plan_image
from memory_source import ProcessIdentity
from quarry_app import DesktopSession, LayerLoader, MapLoader, load_renderer_stages
from quarry_renderer import SceneRenderer


def key(scene):
    return 11, 100, Path("fixture"), scene


def eventually(check):
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        result = check()
        if result:
            return result
        time.sleep(.005)
    raise AssertionError("Background map worker did not settle")


def scene_fixture():
    face = ((0., 0., -40.), (30., 0., -40.), (30., 0., 0.), (0., 0., 0.))
    config = {"basic": {"worldRectLeftBottom": {"x": 0, "y": -40},
                        "worldRectRightTop": {"x": 40, "y": 0}}}
    return SceneMap(1, config, set(), 1, 1, [face], [0],
                    [(face[0], face[1], face[2]), (face[0], face[2], face[3])],
                    {}, "scene", "Fixture", {18: "Underground"}, True)


class ProgressiveMaps(unittest.TestCase):
    def test_first_map_is_usable_while_geometry_is_blocked_then_atomically_upgrades(self):
        released = Event()
        plan, full = Mock(), Mock()
        def stages(root, scene, cancelled):
            yield plan, False
            released.wait(2)
            yield full, True
        loader = MapLoader(stages=stages)
        try:
            eventually(lambda: loader.get(key("A")) is plan)
            self.assertTrue(loader.loading)
            self.assertFalse(loader.complete)
            self.assertFalse(loader.cache)
            for _ in range(3):
                self.assertIs(loader.get(key("A")), plan)
            released.set()
            eventually(lambda: loader.get(key("A")) is full)
            self.assertTrue(loader.complete)
            self.assertIs(loader.cache[key("A")], full)
        finally:
            released.set()

    def test_scene_change_cancels_old_work_and_never_publishes_its_structure(self):
        held, entered, cancelled_seen = Event(), Event(), Event()
        old, new = Mock(), Mock()
        def stages(root, scene, cancelled):
            if scene == "A":
                yield old, False
                entered.set()
                held.wait(2)
                if cancelled():
                    cancelled_seen.set()
                    raise InterruptedError()
                yield Mock(), True
            else:
                yield new, True
        loader = MapLoader(stages=stages)
        try:
            eventually(lambda: loader.get(key("A")) is old)
            self.assertTrue(entered.wait(1))
            self.assertIsNone(loader.get(key("B")))
            held.set()
            eventually(lambda: loader.get(key("B")) is new)
            self.assertTrue(cancelled_seen.is_set())
            self.assertNotIn(key("A"), loader.cache)
        finally:
            held.set()

    def test_final_geometry_error_preserves_live_plan_and_retries_later(self):
        plan = Mock()
        def stages(root, scene, cancelled):
            yield plan, False
            raise OSError("geometry fixture failed")
        loader = MapLoader(stages=stages)
        eventually(lambda: loader.get(key("A")) is plan and not loader.loading)
        self.assertFalse(loader.complete)
        self.assertGreater(loader.retry_at, time.monotonic())
        self.assertIn("底图仍可用", loader.status)
        plan.set_geometry_status.assert_called_once_with("unavailable")
        self.assertIs(loader.get(key("A")), plan)

    def test_two_scene_lru_reuses_complete_renderer_without_reading_assets_again(self):
        factory = Mock(side_effect=lambda root, scene: scene)
        loader = MapLoader(factory)
        for scene in ("A", "B"):
            eventually(lambda: loader.get(key(scene)) == scene)
        self.assertEqual(factory.call_count, 2)
        self.assertEqual(loader.get(key("A")), "A")
        self.assertEqual(factory.call_count, 2)
        eventually(lambda: loader.get(key("C")) == "C")
        self.assertEqual(list(loader.cache), [key("A"), key("C")])
        self.assertEqual(len(loader.cache), 2)

    def test_native_floor_survives_upgrade_and_surface_never_becomes_that_floor(self):
        scene = scene_fixture()
        metadata = replace(scene, faces=[], face_areas=[], triangles=[])
        reader = Mock(side_effect=lambda *a, **kw: Image.new("RGBA", (120, 120), "gray" if kw.get("tier") else "navy"))
        with patch("map_source.load_scene_plan", return_value=metadata), \
             patch("map_source.load_scene_map", return_value=scene), \
             patch("map_source.load_plan_image", reader):
            stages = load_renderer_stages(Path("fixture"), "scene", lambda: False)
            initial, ready = next(stages)
            self.assertFalse(ready)
            self.assertEqual(initial.geometry_status, "loading")
            surface = initial._surface[0].tobytes()
            initial.prepare_layer(18)
            initial.set_layer(18)
            full, ready = next(stages)
            self.assertTrue(ready)
            self.assertTrue(full.layer_ready(18))
            self.assertEqual(full._surface[0].tobytes(), surface)
            full.set_layer(18)
            self.assertEqual(full.plan.tobytes(), initial.plan.tobytes())
            full.prepare_layer(18)
            self.assertEqual(reader.call_count, 2)
            # Only compact triangle arrays remain owned by the renderer.
            self.assertEqual(full.map_uv.__self__.triangles, [])
            self.assertEqual(len(full.tri), 2)
            maps, source = Mock(), Mock()
            maps.get.side_effect = [initial, full]
            source.latest.return_value = {"valid": True, "process_verified": True,
                "pid": 11, "process_created_unix_ms": 100, "session_id": "11-100", "scene": "scene",
                "process_executable_path": "fixture/Endfield.exe", "character_tier": 18,
                "position": {"x": 15, "y": 0, "z": -20}}
            with patch("quarry_app.check_game_process", side_effect=OSError()):
                session = DesktopSession(source, maps)
                self.assertIs(session.poll(11)[0], initial)
                self.assertEqual(session.tier, 18)
                self.assertIs(session.poll(11)[0], full)
                self.assertEqual(session.tier, 18)
                self.assertEqual(full.tier, 18)

    def test_prewarm_starts_only_from_verified_pid_even_before_valid_position(self):
        source, maps = Mock(), Mock()
        source.latest.return_value = {"valid": False, "reason": "probe-mapping-missing"}
        owner = SimpleNamespace(pid=77, session_id="77-100")
        identity = ProcessIdentity("Endfield.exe", 100, "Q:/known/Endfield.exe")
        with patch("quarry_app.check_game_process", return_value=identity) as verify:
            session = DesktopSession(source, maps, owner=owner)
            self.assertIsNone(session.poll(77))
            self.assertIsNone(session.poll(77))
            verify.assert_called_once_with(77)
            maps.prewarm.assert_called_once_with(Path("Q:/known"))
        maps.reset_mock()
        with patch("quarry_app.check_game_process", return_value=replace(identity, name="other.exe")):
            session = DesktopSession(source, maps, owner=owner)
            session.poll(77)
            maps.prewarm.assert_not_called()

    def test_prewarm_is_one_worker_and_navigation_cancels_before_opening_bundle(self):
        warmed, release = Event(), Event()
        def warm(root):
            warmed.set()
            release.wait(2)
        with patch("map_source.warm_map_catalog", side_effect=warm) as reader:
            loader = MapLoader()
            try:
                loader.prewarm(Path("fixture"))
                self.assertTrue(warmed.wait(1))
                loader.prewarm(Path("fixture"))
                self.assertEqual(reader.call_count, 1)
            finally:
                release.set()
        install = SimpleNamespace(files={"first": 1})
        with patch("map_source._reader_path"), patch("map_source._chunk_environments") as chunks:
            with self.assertRaises(InterruptedError):
                _read_navigation(install, {(0, 0): "first"}, cancelled=lambda: True)
            chunks.assert_not_called()
        with self.assertRaises(InterruptedError):
            SceneRenderer(scene_fixture(), cancelled=lambda: True)

    def test_corrupt_surface_falls_back_to_real_navigation_and_can_still_use_a_valid_floor(self):
        scene = scene_fixture()
        metadata = replace(scene, faces=[], face_areas=[], triangles=[])
        def read(root, **kwargs):
            if kwargs.get("tier") is None:
                raise OSError("corrupt native texture")
            return Image.new("RGBA", (120, 120), "gray")
        with patch("map_source.load_scene_plan", return_value=metadata), \
             patch("map_source.load_plan_image", side_effect=read), \
             patch("map_source.load_scene_map", return_value=scene) as nav:
            result = list(load_renderer_stages(Path("fixture"), "scene", lambda: False))
            self.assertEqual(len(result), 1)
            full, ready = result[0]
            self.assertTrue(ready)
            self.assertTrue(full.has_geometry)
            self.assertEqual(len(full.tri), 2)
            self.assertIsNone(full._surface[0])
            self.assertEqual(full.geometry_status, "plan_unavailable")
            nav.assert_called_once()
            full.prepare_layer(18)
            full.set_layer(18)
            self.assertIsNotNone(full.plan)
            self.assertEqual(full.tier, 18)
            full.set_layer(None)
            self.assertIsNone(full.plan)

    def test_corrupt_surface_without_geometry_fails_and_cancel_is_never_treated_as_corruption(self):
        metadata = replace(scene_fixture(), faces=[], face_areas=[], triangles=[])
        with patch("map_source.load_scene_plan", return_value=metadata), \
             patch("map_source.load_plan_image", side_effect=ValueError("bad pixels")), \
             patch("map_source.load_scene_map", return_value=metadata):
            with self.assertRaisesRegex(MapDataUnavailable, "bad pixels"):
                list(load_renderer_stages(Path("fixture"), "scene", lambda: False))
        with patch("map_source.load_scene_plan", return_value=metadata), \
             patch("map_source.load_plan_image", side_effect=InterruptedError()), \
             patch("map_source.load_scene_map") as nav:
            with self.assertRaises(InterruptedError):
                list(load_renderer_stages(Path("fixture"), "scene", lambda: False))
            nav.assert_not_called()

    def test_texture_cancellation_interrupts_batch_reads_and_skips_later_texture_decode(self):
        stopped = Event()
        first = Mock()
        first.read.side_effect = lambda: (stopped.set(), b"first")[1]
        second = Mock()
        install = SimpleNamespace(files={"a": first, "b": second})
        with patch("map_source._unpack_bundles", side_effect=lambda data: list(data)):
            with self.assertRaises(InterruptedError):
                list(_tile_images(install, {"a": "a", "b": "b"}, ["a", "b"], cancelled=stopped.is_set))
        first.read.assert_called_once()
        second.read.assert_not_called()
        stopped.clear()
        texture = SimpleNamespace(m_Name="a", image=Image.new("RGBA", (2, 2)))
        objects = [Mock(), Mock()]
        for obj in objects:
            obj.type.name = "Texture2D"
            obj.read.return_value = texture
        with patch("map_source._unpack_bundles", return_value=iter(SimpleNamespace(objects=[obj]) for obj in objects)):
            tiles = _tile_images(install, {"a": "a", "b": "b"}, ["a", "b"], cancelled=stopped.is_set)
            next(tiles)
            stopped.set()
            with self.assertRaises(InterruptedError):
                next(tiles)
        objects[0].read.assert_called_once()
        objects[1].read.assert_not_called()

    def test_plan_assembly_stops_after_current_paste_instead_of_requesting_the_next_tile(self):
        scene = scene_fixture()
        rectangles = {
            "a": {"worldLeftBottom": {"x": 0, "y": -40}, "worldRightTop": {"x": 20, "y": 0}},
            "b": {"worldLeftBottom": {"x": 20, "y": -40}, "worldRightTop": {"x": 40, "y": 0}}}
        scene.config["highChunks"] = rectangles
        scene.ui_assets = {"a.asset": "a", "b.asset": "b"}
        stopped, yielded = Event(), []
        def tiles(*args, **kwargs):
            for name in ("a", "b"):
                yielded.append(name)
                yield name, Image.new("RGBA", (2, 4))
        native_paste = Image.Image.paste
        def paste(image, *args, **kwargs):
            native_paste(image, *args, **kwargs)
            stopped.set()
        install = SimpleNamespace(version=1, files={"a": 1, "b": 1})
        with patch("map_source._installation", return_value=install), \
             patch("map_source._tile_images", side_effect=tiles) as read, \
             patch.object(Image.Image, "paste", paste):
            with self.assertRaises(InterruptedError):
                load_plan_image(Path("fixture"), quarry=scene, cancelled=stopped.is_set)
        self.assertEqual(yielded, ["a"])
        self.assertEqual(read.call_args.kwargs["cancelled"], stopped.is_set)

    def test_cancelled_native_floor_does_not_enter_the_corrupt_resource_retry_delay(self):
        layers, renderer = LayerLoader(), Mock()
        renderer.prepare_layer.side_effect = InterruptedError()
        renderer.layer_ready.return_value = False
        layers._prepare(renderer, 18)
        with patch("quarry_app.Thread") as worker:
            self.assertEqual(layers.ensure(renderer, 18), "loading")
            worker.return_value.start.assert_called_once()
        self.assertIsNone(layers.failed)
        self.assertEqual(layers.retry_at, 0)


if __name__ == "__main__":
    unittest.main()
