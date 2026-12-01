"""Desktop lifecycle checks using fixture samples, without launching or driving the game."""
import os
from io import BytesIO
from pathlib import Path
import subprocess
import sys
import tempfile
from threading import Event, Thread
import time
import unittest
from unittest.mock import Mock, patch

from PIL import Image

from quarry_app import (AUTO, AsyncFrameRenderer, DesktopSession, FramePresenter, LayeredSurface, ManagedOwner, MapLoader, OpacityControls,
                        _desktop_loop, display_key, displayed_edge_indicator, displayed_iso_rect, opacity_notice, output_image, position_overlay,
                        iso_preview, premultiplied_bgra, run_desktop, target_key, usable_frame)


def position(pid=11, **changes):
    return dict({
        "valid": True, "process_verified": True, "pid": pid, "scene": "map01_lv003",
        "process_created_unix_ms": 100, "process_executable_path": str(Path("fixture") / "Endfield.exe"),
        "session_id": "first", "generation": 1, "sequence": 1,
        "received_utc_ms": int(time.time() * 1000), "position": {"x": 1, "y": 2, "z": 3},
    }, **changes)


class AsyncDrawingTests(unittest.TestCase):
    def wait_result(self, worker):
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            result = worker.take()
            if result is not None:
                return result
            time.sleep(.002)
        self.fail("drawing worker did not complete")

    def test_busy_renderer_does_not_block_requests_and_pending_frames_coalesce(self):
        entered, release = Event(), Event()
        calls = []
        def render(sample, **kwargs):
            calls.append(sample["sequence"])
            if sample["sequence"] == 1:
                entered.set()
                release.wait(2)
            return Image.new("RGBA", (kwargs["width"], 60))
        renderer = Mock(render=render)
        worker = AsyncFrameRenderer()
        try:
            worker.request(1, "scene", renderer, position(sequence=1), 100, False, None)
            self.assertTrue(entered.wait(1))
            start = time.monotonic()
            for i in range(2, 22):
                worker.request(i, "scene", renderer, position(sequence=i), 100, False, None)
            self.assertLess(time.monotonic() - start, .05)
            release.set()
            deadline = time.monotonic() + 2
            while len(calls) < 2 and time.monotonic() < deadline:
                time.sleep(.002)
            self.assertEqual(calls, [1, 21])
            result = self.wait_result(worker)
            if result[0] == 1:
                result = self.wait_result(worker)
            self.assertEqual(result[0], 21)
        finally:
            release.set()
            worker.close()

    def test_invalidation_discards_old_scene_work_and_allows_new_scene(self):
        entered, release = Event(), Event()
        def render(sample, **kwargs):
            if sample["sequence"] == 1:
                entered.set()
                release.wait(2)
            return Image.new("RGBA", (100, 60))
        renderer = Mock(render=render)
        worker = AsyncFrameRenderer()
        try:
            worker.request(1, "old", renderer, position(sequence=1), 100, False, None)
            self.assertTrue(entered.wait(1))
            worker.invalidate()
            worker.request(2, "new", renderer, position(sequence=2), 100, False, None)
            release.set()
            self.assertEqual(self.wait_result(worker)[:2], (2, "new"))
        finally:
            release.set()
            worker.close()

    def test_move_and_opacity_reuse_uploaded_pixels_and_resize_previews_immediately(self):
        surface = Mock()
        presenter = FramePresenter(surface)
        raster = Image.new("RGBA", (900, 562))
        presenter.show(1, raster, (100, 100, 900, 562), 85, None)
        presenter.show(1, raster, (110, 120, 900, 562), 85, None)
        presenter.show(1, raster, (110, 120, 900, 562), 65, None)
        self.assertEqual(surface.upload.call_count, 1)
        self.assertEqual(surface.present.call_count, 3)
        presenter.show(1, raster, (110, 120, 1620, 1012), 65, None)
        self.assertEqual(surface.upload.call_count, 2)
        self.assertEqual(surface.upload.call_args.args[0].size, (1620, 1012))

    def test_renderer_error_does_not_kill_worker_and_same_request_can_retry(self):
        renderer = Mock()
        renderer.render.side_effect = [ValueError("fixture drawing error"), Image.new("RGBA", (100, 60))]
        worker = AsyncFrameRenderer()
        try:
            worker.request(1, "scene", renderer, position(), 100, False, None)
            self.assertIsInstance(self.wait_result(worker)[-1], ValueError)
            worker.request(1, "scene", renderer, position(), 100, False, None)
            result = self.wait_result(worker)
            self.assertIsNone(result[-1])
            self.assertEqual(result[3].size, (100, 60))
        finally:
            worker.close()
        self.assertFalse(worker.worker.is_alive())

    def test_layer_is_snapshotted_when_submitted_not_when_drawing_eventually_starts(self):
        entered, release = Event(), Event()
        class Renderer:
            layer = "A"
            def capture_layer(self):
                return self.layer
            def render(self, sample, *, layer_snapshot, **kwargs):
                if sample["sequence"] == 0:
                    entered.set()
                    release.wait(2)
                return Image.new("RGBA", (10, 10), "navy" if layer_snapshot == "A" else "red")
        renderer, worker = Renderer(), AsyncFrameRenderer()
        try:
            worker.request(0, ("old", None), renderer, position(sequence=0), 10, False, None)
            self.assertTrue(entered.wait(1))
            worker.request(1, ("A", None), renderer, position(sequence=1), 10, False, None)
            renderer.layer = "B"
            release.set()
            result = self.wait_result(worker)
            if result[0] == 0:
                result = self.wait_result(worker)
            self.assertEqual(result[0], 1)
            self.assertEqual(result[3].getpixel((0, 0)), (0, 0, 128, 255))
        finally:
            release.set()
            worker.close()

    def test_frame_acceptance_handles_rotating_views_and_rejects_other_layers(self):
        sample = position()
        old_view, current_view = (0, 0, 1, True, None), (30, 10, 1.2, False, (1, 2, 3))
        base = ("renderer", "scene", 18)
        finished = (1, (base, old_view), sample, Image.new("RGBA", (10, 10)), None)
        moving = position(position={"x": 2, "y": 3, "z": 4})
        self.assertTrue(usable_frame(finished, (base, current_view), moving))
        self.assertFalse(usable_frame(finished, (("renderer", "scene", 19), current_view), moving))
        self.assertFalse(usable_frame(finished, (base, current_view), moving, sample["received_utc_ms"] + 501))
        # Pure resizing/rotation of an unchanged player remains usable without
        # hiding the controls while expensive new detail is being prepared.
        self.assertTrue(usable_frame(finished, (base, current_view), sample, sample["received_utc_ms"] + 5000))

    def test_slow_first_frame_recovers_while_twenty_hz_player_samples_continue(self):
        class Renderer:
            calls = 0
            def render(self, sample, **kwargs):
                self.calls += 1
                time.sleep(.6 if self.calls == 1 else .02)
                return Image.new("RGBA", (10, 10))
        worker, renderer = AsyncFrameRenderer(), Renderer()
        context = ("scene-layer", (0, 0, 1, True, None))
        accepted, stale = 0, 0
        try:
            for index in range(18):
                current = position(sequence=index, position={"x": index, "y": 2, "z": 3})
                worker.request(index, context, renderer, current, 10, False, None)
                finished = worker.take()
                if finished:
                    if usable_frame(finished, context, current):
                        accepted += 1
                    else:
                        stale += 1
                time.sleep(.05)
            self.assertGreaterEqual(accepted, 3)
            self.assertGreaterEqual(renderer.calls, 4)
        finally:
            worker.close()

    def test_zoom_preview_reprojects_pixels_exactly_but_never_fakes_three_dimensional_rotation(self):
        import numpy as np
        from PIL import ImageDraw
        class Projection:
            has_geometry = True
            def native_layout(self, width, show_plan=True, *, view_mask=None):
                return {"width": width, "iso": (width // 2, 20, width - 10, round(width*.3))}
            def native_transforms(self, layout, xyz, viewport):
                x, y, right, bottom = layout["iso"]
                return ((layout["width"] / 100 * viewport[2], np.array([(x+right)*.5, (y+bottom)*.5])), (1, 0))
        renderer = Projection()
        sample = position()
        old_view, new_view = (0., 0., 1., False, (0, 0, 0)), (0., 0., 1.5, False, (0, 0, 0))
        raster = Image.new("RGBA", (900, 562), (0, 0, 0, 0))
        old_scale, old_offset = renderer.native_transforms(renderer.native_layout(900), None, old_view)[0]
        world = np.array([5., 2.])
        old_point = world * old_scale + old_offset
        ImageDraw.Draw(raster).ellipse((old_point[0]-3, old_point[1]-3, old_point[0]+3, old_point[1]+3), fill="red")
        preview = iso_preview(renderer, raster, sample, old_view, 1620, sample, new_view, False)
        surface = Mock()
        FramePresenter(surface).show(1, raster, (0, 0, 1620, 1012), 85, None, preview)
        image = surface.upload.call_args.args[0]
        scale, offset = renderer.native_transforms(renderer.native_layout(1620), None, new_view)[0]
        target = tuple(map(round, world * scale + offset))
        self.assertEqual(image.getpixel(target), (255, 0, 0, 255))
        orbit_view = (20., 10., 1.5, False, (0, 0, 0))
        self.assertIsNone(iso_preview(renderer, raster, sample, old_view, 1620, sample, orbit_view, False))
        base_quaternion_view = (*old_view, 0., 0., (1., 0., 0., 0.))
        rotated_quaternion_view = (*new_view, 0., 0., (0., 1., 0., 0.))
        self.assertIsNone(iso_preview(renderer, raster, sample, base_quaternion_view,
                                      1620, sample, rotated_quaternion_view, False))
        hidden_plan_view = (*old_view, 0., 0., (1., 0., 0., 0.), False)
        self.assertIsNone(iso_preview(renderer, raster, sample, old_view,
                                      900, sample, hidden_plan_view, False))
        for mask in (1, 3, 4, 5):
            # Any layout change must await a full native frame, including
            # hiding the section while the plan remains visible.
            changed_view = (*new_view, 0., 0., (1., 0., 0., 0.), mask)
            self.assertIsNone(iso_preview(renderer, raster, sample, old_view,
                                          1620, sample, changed_view, False))
        no_iso_old = (*old_view, 0., 0., (1., 0., 0., 0.), 5)
        no_iso_new = (*new_view, 0., 0., (1., 0., 0., 0.), 5)
        self.assertIsNone(iso_preview(renderer, raster, sample, no_iso_old,
                                      1620, sample, no_iso_new, False))

    def test_resize_with_pending_orbit_hits_actual_scaled_pixels_until_native_frame_arrives(self):
        renderer = Mock(has_geometry=True)
        renderer.iso_content_rect.return_value = (420, 82, 450, 200)
        raster = Image.new("RGBA", (900, 562))
        # Different pending angle cannot be synthesized from the old image.
        # The visible old panel is scaled, so its hit box must scale as well.
        rect = displayed_iso_rect(renderer, raster, (1620, 1012), False, None)
        self.assertEqual(rect, (756, 148, 810, 360))
        renderer.iso_content_rect.assert_called_with(900, False, view_mask=7)
        renderer.iso_content_rect.return_value = (24, 82, 852, 200)
        hidden_view = (0., 0., 1., True, None, 0., 0., (1., 0., 0., 0.), False)
        rect = displayed_iso_rect(renderer, raster, (1620, 1012), False, None, hidden_view)
        self.assertEqual(rect, (43, 148, 1534, 360))
        renderer.iso_content_rect.assert_called_with(900, False, view_mask=6)
        renderer.iso_content_rect.return_value = None
        for mask in (1, 4, 5):
            # Input uses the actual old raster's selection until the pending
            # frame arrives. A hidden ISO cannot receive pan, zoom, or orbit.
            raster_view = (*hidden_view[:8], mask)
            self.assertIsNone(displayed_iso_rect(renderer, raster, (1620, 1012), False, None, raster_view))
            renderer.iso_content_rect.assert_called_with(900, False, view_mask=mask)
        # A valid projection preview explicitly replaces the native-sized panel.
        preview = ((420, 82, 870, 282), (760, 82, 1600, 500), (1, 0, 0, 0, 1, 0))
        self.assertEqual(displayed_iso_rect(renderer, raster, (1620, 1012), False, preview), (760, 82, 840, 418))

    def test_actual_scene_renderer_async_layer_snapshot_and_orbit(self):
        import numpy as np
        from types import SimpleNamespace
        from PIL import ImageChops
        from overlay_controls import OverlayState
        from quarry_renderer import SceneRenderer
        faces = [((0, y, -40), (30, y, -40), (30, y, 0), (0, y, 0)) for y in (0, 15)]
        scene = SimpleNamespace(scene_id="map01_lv003", display_name="异步集成测试", tier_names={18: "楼层"},
                                faces=faces, triangles=[(f[0], f[i], f[i+1]) for f in faces for i in (1, 2)],
                                map_uv=lambda x, z: (x/40, -z/40))
        renderer = SceneRenderer(scene, Image.new("RGBA", (80, 80), "navy"),
                                 tier_images=[(18, Image.new("RGBA", (80, 80), "gray"))])
        sample = position(position={"x": 15, "y": 4, "z": -20})
        initial_view = (0., 0., 1., True, None, 0., 0.)
        orbit_view = (30., 20., 1.2, False, (15., 4., -20.), .08, -.04)
        layout = renderer.native_layout(480)
        xyz = np.array([15., 4., -20.])
        chosen = xyz + [1., 2., -1.]
        before_scale, before_offset = renderer.native_transforms(layout, xyz, orbit_view)[0]
        before_pixel = renderer.orbit_axes(orbit_view) @ chosen * before_scale + before_offset
        il, it, ir, ib = layout["iso"]
        cursor_point = ((before_pixel[0]-il)/(ir-il)-.5, (before_pixel[1]-it)/(ib-it)-.54)
        view_state = OverlayState(OpacityControls())
        view_state.iso_angles, view_state.iso_zoom = orbit_view[:2], orbit_view[2]
        view_state.iso_follow, view_state.iso_anchor = False, orbit_view[4]
        view_state.iso_offset = orbit_view[5:7]
        view_state.zoom_iso(120, tuple(xyz), cursor_point)
        orbit_view = view_state.iso_viewport()
        after_scale, after_offset = renderer.native_transforms(layout, xyz, orbit_view)[0]
        after_pixel = renderer.orbit_axes(orbit_view) @ chosen * after_scale + after_offset
        np.testing.assert_allclose(after_pixel, before_pixel, atol=1e-8)
        renderer.set_layer(18)
        snapshot = renderer.capture_layer()
        expected = renderer.render(sample, width=480, viewport=orbit_view, editable=True, layer_snapshot=snapshot)
        normal = renderer.render(sample, width=480, viewport=initial_view, editable=True, layer_snapshot=snapshot)
        iso = renderer.iso_content_rect(480)
        box = (iso[0], iso[1], iso[0]+iso[2], iso[1]+iso[3])
        self.assertIsNotNone(ImageChops.difference(expected.crop(box), normal.crop(box)).getbbox(alpha_only=False))
        renderer.set_layer(None)
        entered, release = Event(), Event()
        class Delayed:
            def capture_layer(self):
                return renderer.capture_layer()
            def render(self, current, **kwargs):
                if current["sequence"] == 0:
                    entered.set()
                    release.wait(2)
                return renderer.render(current, **kwargs)
        wrapped, worker = Delayed(), AsyncFrameRenderer()
        context = ((id(renderer), "map01_lv003", 18), orbit_view)
        try:
            worker.request(0, ((id(renderer), "map01_lv003", None), initial_view), wrapped,
                           dict(sample, sequence=0), 480, False, initial_view, True)
            self.assertTrue(entered.wait(1))
            renderer.set_layer(18)
            worker.request(1, context, wrapped, dict(sample, sequence=1), 480, False, orbit_view, True)
            renderer.set_layer(None)  # The queued floor-18 frame must retain its submitted art.
            release.set()
            result = self.wait_result(worker)
            if result[0] == 0:
                result = self.wait_result(worker)
            self.assertIsNone(result[-1])
            self.assertTrue(usable_frame(result, context, sample))
            self.assertIsNone(ImageChops.difference(result[3], expected).getbbox(alpha_only=False))
            self.assertFalse(usable_frame(result, ((id(renderer), "map01_lv003", None), orbit_view), sample))
            # The offscreen badge is overlaid after old-width image scaling, then
            # hit-tested by the same actual HWND coordinates. It never mutates
            # the worker's cached pixels or resets the user's orbit/zoom.
            from test_overlay_controls import NativeControlsTests
            far_view = (*orbit_view[:5], 1.5, -.2)
            far = renderer.render(sample, width=480, viewport=far_view, layer_snapshot=snapshot, edge_indicator=False)
            pixels_before = far.tobytes()
            size = (900, 562)
            badge = displayed_edge_indicator(renderer, far, sample, far_view, size, sample, far_view, False, None)
            self.assertIsNotNone(badge)
            surface = Mock()
            FramePresenter(surface).show(1, far, (10, 10, *size), 85, None, edge=badge,
                                         edge_drawer=renderer.draw_edge_indicator, editable=True)
            self.assertEqual(far.tobytes(), pixels_before)
            hit = badge["hit_rect"]
            self.assertEqual(surface.upload.call_args.args[0].getpixel(hit[:2]), (255, 220, 66, 255))
            fixture = NativeControlsTests()
            fixture.setUp()
            try:
                fixture.unlock()
                fixture.gui.SetWindowPos(fixture.body, 0, 10, 10, *size,
                                         fixture.c.SWP_NOACTIVATE | fixture.c.SWP_NOZORDER)
                fixture.controls.frame(fixture.owner, (0, 0, 1280, 720), (10, 10, *size), time.time()*1000+500,
                                       iso_rect=displayed_iso_rect(renderer, far, size, False, None),
                                       sample=sample, scene_key=("first", scene.scene_id), edge_rect=hit)
                fixture.controls.state.iso_angles = far_view[:2]
                fixture.controls.state.iso_zoom = far_view[2]
                fixture.controls.state.iso_follow = False
                fixture.controls.state.iso_anchor = far_view[4]
                fixture.controls.state.iso_offset = far_view[5:]
                fixture.click(fixture.body, hit[0]+10, hit[1]+12)
                centered = fixture.controls.state.iso_viewport()
                self.assertEqual(centered[:3], far_view[:3])
                self.assertEqual(centered[3:], (True, None, 0., 0.))
                self.assertIsNone(renderer.edge_indicator(480, sample, centered))
                layout = renderer.native_layout(480)
                scale, offset = renderer.native_transforms(layout, xyz, centered)[0]
                il, it, ir, ib = layout["iso"]
                np.testing.assert_allclose(renderer.orbit_axes(centered) @ xyz * scale + offset,
                                           [(il+ir)*.5, it+(ib-it)*.54], atol=1e-8)
            finally:
                fixture.tearDown()
        finally:
            release.set()
            worker.close()
            if renderer._gpu is not None:
                renderer._gpu.close()
        self.assertFalse(worker.worker.is_alive())


class OpacityTests(unittest.TestCase):
    def test_keypad_adjusts_immediately_then_repeats_with_delay_and_never_reads_inactive(self):
        control = OpacityControls()
        keys = Mock(return_value=0)
        self.assertFalse(control.poll(False, 0, keys))
        keys.assert_not_called()
        keys.side_effect = lambda key: 0x8000 if key == 0x6b else 0
        self.assertTrue(control.poll(True, 0, keys))
        self.assertEqual(control.percent, 90)
        self.assertFalse(control.poll(True, .39, keys))
        self.assertTrue(control.poll(True, .4, keys))
        self.assertEqual(control.percent, 95)
        self.assertFalse(control.poll(True, .49, keys))
        self.assertTrue(control.poll(True, .5, keys))
        self.assertEqual(control.percent, 100)
        # The NumLock/navigation keys are never consulted for keypad operators.
        self.assertEqual({call.args[0] for call in keys.call_args_list}, {0x6b, 0x6d})
        keys.side_effect = lambda key: 0x8000 if key == 0x6d else 0
        self.assertTrue(control.poll(True, .51, keys))
        self.assertEqual(control.percent, 95)
        control.poll(False, .52, keys)
        self.assertTrue(control.poll(True, .53, keys))
        self.assertEqual(control.percent, 90)

    def test_opacity_bounds_simultaneous_keys_and_hint_expiration(self):
        control = OpacityControls()
        for i in range(30):
            control.poll(True, i, lambda key: 0x8000 if key == 0x6d else 0)
        self.assertEqual(control.percent, 25)
        self.assertEqual(control.notice(31), 25)
        self.assertIsNone(control.notice(31.5))
        self.assertFalse(control.poll(True, 32, lambda key: 0x8000))
        for i in range(33, 60):
            control.poll(True, i, lambda key: 0x8000 if key == 0x6b else 0)
        self.assertEqual(control.percent, 100)
        control.poll(False, 60)
        self.assertEqual(control.percent, 100)

    def test_png_alpha_becomes_premultiplied_bgra_without_opaque_background(self):
        image = Image.new("RGBA", (2, 2))
        image.putdata([(200, 100, 50, 128), (255, 90, 40, 0), (10, 20, 30, 255), (80, 40, 20, 64)])
        png = BytesIO()
        image.save(png, format="PNG")
        png.seek(0)
        with Image.open(png) as loaded:
            pixels = premultiplied_bgra(loaded)
        self.assertEqual(pixels, bytes([25, 50, 100, 128, 0, 0, 0, 0,
                                       30, 20, 10, 255, 5, 10, 20, 64]))
        self.assertEqual(image.getpixel((1, 0)), (255, 90, 40, 0))

    def test_opacity_hint_preserves_original_and_transparent_canvas(self):
        image = Image.new("RGBA", (960, 650), (0, 0, 0, 0))
        annotated = opacity_notice(image, 85)
        self.assertEqual(annotated.mode, "RGBA")
        self.assertIsNone(image.getbbox())
        self.assertEqual(annotated.getpixel((400, 300))[3], 0)
        self.assertIsNotNone(annotated.getbbox())

    @unittest.skipUnless(os.name == "nt", "Windows layered surface")
    def test_native_layered_window_accepts_alpha_surface_while_hidden_and_releases_it(self):
        import ctypes
        import win32api
        import win32con as c
        import win32gui as gui
        wc = gui.WNDCLASS()
        wc.hInstance = win32api.GetModuleHandle(None)
        wc.lpszClassName = f"EndfieldMapAlphaTest{os.getpid()}"
        wc.lpfnWndProc = gui.DefWindowProc
        atom = gui.RegisterClass(wc)
        window = gui.CreateWindowEx(c.WS_EX_LAYERED | c.WS_EX_NOACTIVATE | c.WS_EX_TOOLWINDOW,
                                   atom, "Hidden alpha fixture", c.WS_POPUP, 0, 0, 0, 0, 0, 0, wc.hInstance, None)
        surface = LayeredSurface()
        foreground = gui.GetForegroundWindow()
        try:
            for size in ((2, 2), (3, 1)):
                image = Image.new("RGBA", size, (200, 100, 50, 128))
                surface.upload(image)
                self.assertEqual(ctypes.string_at(surface.bits, size[0] * size[1] * 4), premultiplied_bgra(image))
                with patch("win32gui.UpdateLayeredWindow", wraps=gui.UpdateLayeredWindow) as present:
                    surface.present(window, (0, 0), 85)
                    self.assertEqual(present.call_args.args[-2:], ((c.AC_SRC_OVER, 0, 217, c.AC_SRC_ALPHA), c.ULW_ALPHA))
                self.assertEqual(gui.GetWindowRect(window), (0, 0, *size))
                self.assertFalse(gui.IsWindowVisible(window))
            self.assertEqual(gui.GetForegroundWindow(), foreground)
        finally:
            surface.close()
            surface.close()
            gui.DestroyWindow(window)
            gui.UnregisterClass(atom, wc.hInstance)
        self.assertIsNone(surface.bitmap)
        self.assertIsNone(surface.dc)


class DesktopTests(unittest.TestCase):
    def test_menu_hides_overlay_but_keeps_map_and_selected_layer_for_return(self):
        source, maps, visual = Mock(), Mock(), Mock()
        renderer = maps.get.return_value
        renderer.layer_choices = {None: "地表", 17: "地下"}
        session = DesktopSession(source, maps, visual=visual)
        source.latest.return_value = position(character_tier=17, main_hud=True, ui_state="main-hud")
        self.assertIs(session.poll(11)[0], renderer)
        session.select_layer(17)
        session.poll(11)
        maps.get.reset_mock()
        visual.read.reset_mock()
        source.latest.return_value = position(character_tier=17, main_hud=False, ui_state="not-main-hud")
        self.assertIsNone(session.poll(11))
        self.assertIs(session.renderer, renderer)
        self.assertEqual(session.selection, 17)
        self.assertEqual(session.tier, 17)
        self.assertIn("自动隐藏", session.status)
        maps.get.assert_not_called()
        maps.reset.assert_not_called()
        visual.read.assert_not_called()
        source.latest.return_value = position(character_tier=17, main_hud=True, ui_state="main-hud",
                                              position={"x": 5, "y": 6, "z": 7})
        returned, sample = session.poll(11)
        self.assertIs(returned, renderer)
        self.assertEqual(sample["position"], {"x": 5, "y": 6, "z": 7})
        self.assertEqual(session.selection, 17)
        maps.reset.assert_not_called()

    def test_legacy_or_contradictory_ui_state_does_not_hide_gameplay(self):
        source, maps = Mock(), Mock()
        maps.get.return_value.layer_choices = {None: "地表"}
        session = DesktopSession(source, maps)
        for fields in ({}, {"main_hud": None, "ui_state": "unknown"}, {"main_hud": 0},
                       {"main_hud": False, "ui_state": "main-hud"}, {"ui_state": "not-main-hud"}):
            source.latest.return_value = position(character_tier=0, **fields)
            self.assertIsNotNone(session.poll(11), fields)

    @unittest.skipUnless(os.name == "nt", "Windows overlay ownership")
    def test_overlay_recovers_demoted_or_hidden_window_without_rect_change(self):
        import win32con as c
        rect = (10, 20, 300, 200)
        with patch("win32process.GetWindowThreadProcessId", return_value=(1, 11)), \
                patch("win32gui.GetWindow", return_value=20), \
                patch("win32gui.SetWindowLong") as bind, \
                patch("win32gui.GetWindowLong", return_value=c.WS_EX_TOPMOST) as style, \
                patch("win32gui.IsWindowVisible", return_value=True) as visible, \
                patch("win32gui.SetWindowPos") as place:
            self.assertFalse(position_overlay(30, 20, 11, rect, rect))
            place.assert_not_called()
            style.return_value = 0
            self.assertTrue(position_overlay(30, 20, 11, rect, rect))
            style.return_value = c.WS_EX_TOPMOST
            visible.return_value = False
            self.assertTrue(position_overlay(30, 20, 11, rect, rect))
            bind.assert_not_called()
            self.assertEqual(place.call_count, 2)
            place.assert_called_with(30, c.HWND_TOPMOST, *rect,
                                     c.SWP_NOACTIVATE | c.SWP_NOOWNERZORDER | c.SWP_SHOWWINDOW)

    @unittest.skipUnless(os.name == "nt", "Windows overlay ownership")
    def test_native_popup_rebinds_only_to_expected_process_without_focus_change(self):
        import win32api
        import win32con as c
        import win32gui as gui
        wc = gui.WNDCLASS()
        wc.hInstance = win32api.GetModuleHandle(None)
        wc.lpszClassName = f"EndfieldMapOwnershipTest{os.getpid()}"
        wc.lpfnWndProc = gui.DefWindowProc
        atom = gui.RegisterClass(wc)
        windows = []
        foreground = gui.GetForegroundWindow()
        try:
            for _ in range(3):
                windows.append(gui.CreateWindowEx(c.WS_EX_NOACTIVATE | c.WS_EX_TOOLWINDOW,
                    atom, "Hidden ownership fixture", c.WS_POPUP, 0, 0, 0, 0, 0, 0, wc.hInstance, None))
            first, second, overlay = windows
            native_place = gui.SetWindowPos
            def place_hidden(hwnd, after, x, y, width, height, flags):
                # Exercise native ownership/z-order while keeping fixtures hidden.
                native_place(hwnd, after, x, y, width, height, flags & ~c.SWP_SHOWWINDOW)
            with patch("win32gui.SetWindowPos", side_effect=place_hidden):
                for owner in (first, second):
                    self.assertTrue(position_overlay(overlay, owner, os.getpid(), (0, 0, 10, 10), None))
                    self.assertEqual(gui.GetWindow(overlay, c.GW_OWNER), owner)
                    self.assertFalse(gui.GetWindowLong(overlay, c.GWL_STYLE) & c.WS_CHILD)
                    self.assertFalse(gui.IsWindowVisible(overlay))
                with self.assertRaises(ValueError):
                    position_overlay(overlay, first, os.getpid() + 1, (0, 0, 10, 10), None)
                self.assertEqual(gui.GetWindow(overlay, c.GW_OWNER), second)
                self.assertEqual(gui.GetForegroundWindow(), foreground)
        finally:
            for window in reversed(windows):
                if gui.IsWindow(window):
                    gui.DestroyWindow(window)
            gui.UnregisterClass(atom, wc.hInstance)

    @unittest.skipUnless(os.name == "nt", "Windows overlay lifecycle")
    def test_destroyed_popup_recreates_during_same_activation_and_cleans_up(self):
        import win32api
        import win32event as event
        import win32gui as gui
        stop = event.CreateEvent(None, True, False, None)
        session = Mock()
        session.poll.return_value = None
        session.status = "fixture"
        windows = []
        native_create = gui.CreateWindowEx
        def create(*args):
            window = native_create(*args)
            windows.append(window)
            return window
        def pump():
            gui.DestroyWindow(windows[-1])
            if len(windows) == 2:
                event.SetEvent(stop)
            return False
        try:
            with patch("win32gui.CreateWindowEx", side_effect=create), \
                    patch("win32gui.PumpWaitingMessages", side_effect=pump), \
                    patch("win32gui.Shell_NotifyIcon"), \
                    patch("quarry_app.find_game_window", return_value=(0, None)):
                _desktop_loop(session, stop)
            self.assertEqual(len(windows), 2)
            self.assertTrue(all(not gui.IsWindow(window) for window in windows))
            self.assertEqual(session.owner.watch.call_args.args[1](), windows[-1])
        finally:
            win32api.CloseHandle(stop)

    def test_managed_mode_ignores_other_windows_and_previous_probe_sessions(self):
        source, maps = Mock(), Mock()
        owner = Mock(pid=11, session_id="11-405")
        session = DesktopSession(source, maps, owner=owner)
        self.assertIsNone(session.poll(22))
        source.latest.assert_not_called()
        for sample in (position(22, session_id="11-405"), position(session_id="11-404")):
            source.latest.return_value = sample
            self.assertIsNone(session.poll(11))
            maps.get.assert_not_called()
        source.latest.return_value = position(session_id="11-405", character_tier=0)
        maps.get.return_value.layer_choices = {None: "地表"}
        self.assertEqual(session.poll(11)[1]["session_id"], owner.session_id)

    def test_menu_exposes_only_verified_movement_samples_without_loading_or_extra_reads(self):
        source, maps = Mock(), Mock()
        session = DesktopSession(source, maps, owner=Mock(pid=11, session_id="first"))
        for sequence, x in enumerate((1., 3., 1.), 1):
            source.latest.return_value = position(sequence=sequence, main_hud=False, ui_state="not-main-hud",
                                                  position={"x": x, "y": 2., "z": 3.})
            before = source.latest.call_count
            self.assertIsNone(session.poll(11))
            self.assertEqual(session.position_sample["position"]["x"], x)
            self.assertEqual(source.latest.call_count, before+1)
        maps.get.assert_not_called()
        for invalid in (position(22), position(session_id="previous"), position(valid=False)):
            source.latest.return_value = invalid
            self.assertIsNone(session.poll(11))
            self.assertIsNone(session.position_sample)

    @unittest.skipUnless(os.name == "nt", "Windows managed presentation")
    def test_activation_eof_during_real_window_loop_and_blocked_map_load(self):
        import msvcrt
        pid = os.getpid()
        read_fd, write_fd = os.pipe()
        read = self.enterContext(os.fdopen(read_fd, "rb"))
        write = self.enterContext(os.fdopen(write_fd, "wb"))
        owner = ManagedOwner(pid, f"{pid}-7", stdin_handle=msvcrt.get_osfhandle(read.fileno()))
        loading, release = Event(), Event()
        def slow_load(_root, _scene):
            loading.set()
            release.wait(5)
        loader = MapLoader(slow_load)
        source = Mock()
        source.latest.return_value = position(pid, session_id=owner.session_id, character_tier=0)
        errors = []
        def run():
            try:
                run_desktop(owner)
            except Exception as exc:
                errors.append(exc)
        with patch("quarry_app.MapLoader", return_value=loader), patch("quarry_app.MemorySource", return_value=source), \
                patch("quarry_app.find_game_window", return_value=(0, pid)):
            desktop = Thread(target=run, daemon=True)
            desktop.start()
            try:
                self.assertTrue(loading.wait(3), str(errors))
                write.close()
                desktop.join(1.2)
                self.assertFalse(desktop.is_alive())
            finally:
                write.close()
                release.set()
                desktop.join(2)
            self.assertFalse(errors, errors)

    @unittest.skipUnless(os.name == "nt", "Windows managed presentation")
    def test_separate_activation_pipes_and_actual_child_exit(self):
        import win32con
        import win32gui
        import win32process

        game_pid = os.getpid()  # The test runner has no game identity or map data.
        # Windows venv python.exe is a redirector: Popen.pid can belong to the
        # launcher rather than the interpreter creating the actual HUD window.
        bootstrap = ("import os,runpy,sys; print('HUD_TEST_PID=' + str(os.getpid()), flush=True); "
                     "sys.argv=sys.argv[1:]; runpy.run_path(sys.argv[0], run_name='__main__')")
        args = [sys.executable, "-B", "-c", bootstrap, str(Path(__file__).resolve().parents[1] / "quarry_app.py"),
                "--zml-owner", str(game_pid), "--zml-session", f"{game_pid}-123"]
        def start():
            child = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW)
            def cleanup():
                child.stdin.close()
                try:
                    child.wait(3)
                finally:
                    child.stdout.close()
                    child.stderr.close()
            self.addCleanup(cleanup)
            deadline = time.monotonic() + 6
            pid_ready = Event()
            identity = []
            def read_identity():
                try:
                    identity.append(child.stdout.readline())
                finally:
                    pid_ready.set()
            Thread(target=read_identity, daemon=True).start()
            self.assertTrue(pid_ready.wait(max(0, deadline - time.monotonic())), "HUD interpreter PID handshake timed out")
            self.assertTrue(identity and identity[0].startswith(b"HUD_TEST_PID="), f"Invalid HUD PID handshake: {identity!r}")
            runtime_pid = int(identity[0].partition(b"=")[2])
            while time.monotonic() < deadline and child.poll() is None:
                owned = []
                def inspect(hwnd, _):
                    if win32process.GetWindowThreadProcessId(hwnd)[1] == runtime_pid and win32gui.GetClassName(hwnd) == "EndfieldWorldMapManagedV1":
                        owned.append(hwnd)
                    return True
                win32gui.EnumWindows(inspect, None)
                if owned:
                    self.assertFalse(win32gui.IsWindowVisible(owned[0]))
                    return child, owned[0]
                time.sleep(.025)
            self.fail("Hidden managed window was not created: " + (child.stderr.read().decode("utf-8", "replace") if child.poll() is not None else "timeout"))
        first, _ = start()
        second, hwnd = start()
        first.stdin.close()
        self.assertEqual(first.wait(1.2), 0)
        win32gui.SendMessage(hwnd, win32con.WM_CLOSE, 0, 0)
        self.assertIsNone(second.poll())
        second.stdin.close()
        self.assertEqual(second.wait(1.2), 0)

    def test_display_key_tracks_drawn_state_while_position_source_advances(self):
        renderer = object()
        sample = position()
        key = display_key(renderer, sample, False, 600, None)
        advanced = dict(sample, sequence=789, received_utc_ms=sample["received_utc_ms"]+45)
        self.assertEqual(key, display_key(renderer, advanced, False, 600, None))
        for changed in (position(generation=2), position(session_id="replacement"),
                        position(position={"x": 1, "y": 3, "z": 3})):
            self.assertNotEqual(key, display_key(renderer, changed, False, 600, None))
        self.assertNotEqual(key, display_key(renderer, sample, False, 600, 17))
        self.assertNotEqual(key, display_key(renderer, sample, True, 600, None))
        # A stationary character with unchanged width still needs a new fitted
        # image when only the game's client height changes.
        self.assertNotEqual(display_key(renderer, sample, False, 600, None, max_height=720),
                            display_key(renderer, sample, False, 600, None, max_height=360))

    def test_lifecycle_with_duplicate_or_replaced_player_and_scene(self):
        source, loader = Mock(), Mock()
        visual = Mock()
        visual.read.return_value = None
        session = DesktopSession(source, loader, visual=visual)
        self.assertIsNone(session.poll(None))
        source.latest.assert_not_called()
        for unavailable in ("probe-mapping-missing", "stale-sample", "game-window-missing"):
            source.latest.return_value = {"valid": False, "reason": unavailable}
            self.assertIsNone(session.poll(11))
        source.latest.return_value = position(scene=None)
        self.assertIsNone(session.poll(11))
        loader.get.assert_not_called()
        source.latest.return_value = position()
        loader.get.return_value = None
        loader.status = "正在读取采石场地图"
        self.assertIsNone(session.poll(11))
        renderer = loader.get.return_value = Mock()
        renderer.layer_choices = {None: "地表", 17: "地下"}
        self.assertEqual(session.poll(11)[1]["display_layer_status"], "unknown")
        session.select_layer(17)
        self.assertIsNone(session.poll(11)[1]["display_layer_status"])
        renderer.set_layer.assert_called_with(17)
        self.assertIsNone(session.poll(22))
        source.latest.return_value = position(22, generation=2, session_id="second", position={"x": 5, "y": 6, "z": 7})
        self.assertEqual(session.poll(22)[1]["position"]["y"], 6)
        loader.get.assert_called_with((22, 100, Path("fixture"), "map01_lv003"))
        self.assertIsNone(session.poll(None))
        source.latest.return_value = position(22, process_created_unix_ms=200)
        session.poll(22)
        loader.get.assert_called_with((22, 200, Path("fixture"), "map01_lv003"))
        renderer.set_layer.assert_called_with(17)
        source.latest.return_value = position(22, scene="map01_lv006")
        loader.get.return_value = None
        self.assertIsNone(session.poll(22))
        loader.get.assert_called_with((22, 100, Path("fixture"), "map01_lv006"))
        other = loader.get.return_value = Mock()
        other.layer_choices = {None: "地表"}
        self.assertIsNone(session.poll(22)[1]["display_layer_status"])
        self.assertEqual(session.selection, AUTO)

    def test_auto_layer_neutral_during_loading_and_reacts_to_unknown_or_changed_tier(self):
        source, loader = Mock(), Mock()
        renderer = loader.get.return_value
        renderer.layer_choices = {None: "地表", 17: "下层", 19: "上层"}
        renderer.layer_ready.return_value = False
        visual = Mock()
        visual.read.return_value = None
        session = DesktopSession(source, loader, visual=visual)
        source.latest.return_value = position(character_tier=17)
        self.assertEqual(session.poll(11)[1]["display_layer_status"], "loading")
        renderer.layer_ready.return_value = True
        self.assertIsNone(session.poll(11)[1]["display_layer_status"])
        self.assertEqual(session.tier, 17)
        source.latest.return_value = position(character_tier=77)
        self.assertEqual(session.poll(11)[1]["display_layer_status"], "unavailable")
        self.assertIsNone(session.tier)
        source.latest.return_value = position(character_tier=19)
        self.assertIsNone(session.poll(11)[1]["display_layer_status"])
        self.assertEqual(session.tier, 19)
        session.select_layer(None)
        session.poll(11)
        self.assertIsNone(session.tier)
        session.select_layer(AUTO)
        session.poll(11)
        self.assertEqual(session.tier, 19)
        source.latest.return_value = position(character_tier=None)
        self.assertEqual(session.poll(11)[1]["display_layer_status"], "unknown")
        self.assertIsNone(session.tier)
        source.latest.return_value = position(character_tier=0)
        self.assertIsNone(session.poll(11)[1]["display_layer_status"])
        visual.read.return_value = 0
        source.latest.return_value = position(character_tier=None)
        self.assertEqual(session.poll(11)[1]["display_layer_source"], "minimap")
        source.latest.return_value = position(character_tier=19)
        self.assertEqual(session.poll(11)[1]["display_layer_source"], "native")
        self.assertEqual(session.tier, 19)

    def test_map_loader_drops_late_result_from_previous_game(self):
        from threading import Event
        first = Event()
        def factory(root, scene):
            if scene == "A":
                first.wait(2)
            return scene
        loader = MapLoader(factory)
        self.assertIsNone(loader.get((11, 1, Path("root"), "A")))
        second = (11, 1, Path("root"), "B")
        self.assertIsNone(loader.get(second))
        first.set()
        until = time.monotonic() + 2
        renderer = None
        while time.monotonic() < until and renderer is None:
            renderer = loader.get(second)
            time.sleep(.01)
        self.assertEqual(renderer, "B")
        loader.reset()
        self.assertIsNone(loader.renderer)

    def test_preview_never_calls_position_source(self):
        root, factory, source = Path("game"), Mock(), Mock()
        factory.return_value.render.return_value = Image.new("RGB", (32, 16))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "preview.png"
            factory.return_value.layer_choices = {None: "地表", 31: "地下"}
            output_image(path, root, preview=True, tier=31, source=source, factory=factory)
            with Image.open(path) as image:
                self.assertEqual(image.size, (32, 16))
        factory.assert_called_once_with(root, "map01_lv003")
        factory.return_value.render.assert_called_once_with(None, width=960, compact=False)
        factory.return_value.set_layer.assert_called_once_with(31)
        source.latest.assert_not_called()

    def test_snapshot_observes_again_after_loading_and_keeps_original_on_loss(self):
        source, factory = Mock(), Mock()
        factory.return_value.render.return_value = Image.new("RGB", (32, 16))
        factory.return_value.layer_choices = {None: "地表"}
        second = position(sequence=2)
        source.latest.side_effect = [position(), second]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "live.png"
            output_image(path, None, preview=False, source=source, factory=factory)
            factory.assert_called_once_with(Path("fixture"), "map01_lv003")
            factory.return_value.render.assert_called_once_with(dict(second, display_layer_status=None, display_layer_source="native"), width=960, compact=False)
            original = path.read_bytes()
            for changed in (position(pid=22), position(scene="map01_lv006"), {"valid": False, "reason": "stale-sample"}):
                source.latest.side_effect = [position(), changed]
                with self.assertRaises(ValueError):
                    output_image(path, None, preview=False, source=source, factory=factory)
                self.assertEqual(original, path.read_bytes())

    def test_unverified_source_never_draws_and_resource_override_is_explicit(self):
        source, loader = Mock(), Mock()
        source.latest.return_value = position(process_verified=False)
        self.assertIsNone(DesktopSession(source, loader).poll(11))
        loader.get.assert_not_called()
        with self.assertRaises(ValueError):
            target_key(position(process_executable_path=None), None)
        self.assertEqual(target_key(position(), Path("manual"))[2], Path("manual"))


if __name__ == "__main__":
    unittest.main()
