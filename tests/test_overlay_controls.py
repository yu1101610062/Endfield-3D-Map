"""Real hidden Win32 control fixtures plus input-state checks; no game window or input is used."""
import ctypes
import os
import time
import unittest
from unittest.mock import Mock, patch

from overlay_controls import OverlayControls, OverlayState, point_from_message, toolbar_size
from map_orbit import IDENTITY, drag_orientation, view_mask, effective_view_mask, show_plan, show_iso, show_section
from quarry_app import LayeredSurface, OpacityControls


def mouse_point(x, y):
    return (x & 0xffff) | ((y & 0xffff) << 16)


class ControlStateTests(unittest.TestCase):
    def test_slash_edges_survive_manual_hide_but_automatic_gate_has_priority(self):
        state = OverlayState(OpacityControls())
        down = Mock(return_value=0x8000)
        self.assertTrue(state.poll_visibility(True, down))
        self.assertFalse(state.manual_visible)
        for _ in range(20):
            self.assertFalse(state.poll_visibility(True, down))
        self.assertFalse(state.manual_visible)
        state.poll_visibility(True, lambda _: 0)
        self.assertTrue(state.poll_visibility(True, down))
        self.assertTrue(state.manual_visible)
        down.reset_mock()
        self.assertFalse(state.poll_visibility(False, down))
        down.assert_not_called()
        self.assertTrue(state.manual_visible)
        self.assertEqual({call.args[0] for call in down.call_args_list}, set())
        self.assertFalse(state.poll_visibility(True, down))
        self.assertTrue(state.manual_visible)
        state.poll_visibility(True, lambda _: 0)
        self.assertTrue(state.poll_visibility(True, down))
        self.assertFalse(state.manual_visible)
        state.poll_visibility(False, down)
        self.assertFalse(state.poll_visibility(True, down))
        self.assertFalse(state.manual_visible)

    def test_size_and_drag_position_are_clamped_for_game_resolution_changes(self):
        state = OverlayState(OpacityControls())
        client = (-1920, 40, 1280, 720)
        self.assertEqual(state.panel_width(client, False), 474)
        state.set_scale(180)
        self.assertEqual(state.panel_width(client, False), 853)
        state.position = (900, 650)
        self.assertEqual(state.layout(client, (800, 500)), (-1440, 260, 800, 500))
        self.assertEqual(state.position, (480, 220))
        self.assertEqual(state.layout((-1920, 40, 640, 360), (600, 330)), (-1880, 70, 600, 330))
        self.assertEqual(state.scale, 180)
        self.assertEqual(point_from_message(mouse_point(-50, -400)), (-50, -400))
        self.assertEqual(toolbar_size(960), toolbar_size(1620))
        self.assertEqual(toolbar_size(1620), (194, 34))

    def test_locked_wheel_ignored_and_high_resolution_wheel_accumulates(self):
        state = OverlayState(OpacityControls())
        state.wheel(120)
        self.assertEqual(state.scale, 100)
        state.toggle_lock()
        for _ in range(3):
            state.wheel(30)
        self.assertEqual(state.scale, 100)
        state.wheel(30)
        self.assertEqual(state.scale, 105)
        state.wheel(-240)
        self.assertEqual(state.scale, 95)
        state.wheel(10000)
        self.assertEqual(state.scale, 180)
        state.wheel(-20000)
        self.assertEqual(state.scale, 60)

    def test_iso_zoom_keeps_angles_and_freezes_anchor(self):
        state = OverlayState(OpacityControls())
        state.iso_angles = (20., -15.)
        state.zoom_iso(120, (1, 2, 3))
        self.assertFalse(state.iso_follow)
        self.assertEqual(state.iso_anchor, (1, 2, 3))
        self.assertEqual(state.iso_angles, (20., -15.))
        self.assertAlmostEqual(state.iso_zoom, 1.12)

    def test_view_masks_preserve_legacy_flags_and_never_resolve_to_empty(self):
        base = (0., 0., 1., True, None, 0., 0., IDENTITY)
        self.assertEqual(view_mask(base), 7)
        self.assertEqual(view_mask((*base, True)), 7)
        self.assertEqual(view_mask((*base, False)), 6)
        for mask in range(1, 8):
            view = (*base, mask)
            self.assertEqual(view_mask(view), mask)
            self.assertEqual((show_plan(view), show_iso(view), show_section(view)),
                             tuple(bool(mask & bit) for bit in (1, 2, 4)))
            for available in range(1, 8):
                actual = effective_view_mask(view, available)
                self.assertNotEqual(actual, 0)
                self.assertEqual(actual & ~available, 0)
        for invalid in (0, 8, None, "4", 4.0):
            self.assertEqual(view_mask((*base, invalid)), 7)

    def test_view_toggle_keeps_last_visible_and_preferences_for_unavailable_scenes(self):
        state = OverlayState(OpacityControls())
        self.assertFalse(state.toggle_view(1))
        state.toggle_lock()
        self.assertTrue(state.toggle_view(1))
        self.assertTrue(state.toggle_view(2))
        self.assertEqual(state.view_mask, 4)
        self.assertFalse(state.toggle_view(4))
        self.assertEqual(state.view_mask, 4)
        self.assertEqual(state.visible_views(1), 1)
        self.assertFalse(state.toggle_view(1, 1))
        self.assertEqual(state.view_mask, 4)
        self.assertEqual(state.visible_views(7), 4)
        self.assertTrue(state.poll_visibility(True, lambda _: 0x8000))
        self.assertFalse(state.manual_visible)
        self.assertEqual(state.view_mask, 4)



@unittest.skipUnless(os.name == "nt", "requires native Windows fixtures")
class NativeControlsTests(unittest.TestCase):
    def setUp(self):
        import win32api
        import win32con as c
        import win32gui as gui
        self.gui, self.c = gui, c
        self.app = win32api.GetModuleHandle(None)
        self.foreground_before = gui.GetForegroundWindow()
        self.controls = self.body = None
        wc = gui.WNDCLASS()
        wc.hInstance = self.app
        wc.lpszClassName = f"EndfieldControlsFixture{id(self)}"
        wc.style = c.CS_DBLCLKS
        def procedure(hwnd, msg, wparam, lparam):
            if self.controls is not None and hwnd == self.body:
                result = self.controls.body_message(hwnd, msg, wparam, lparam)
                if result is not None:
                    return result
            return gui.DefWindowProc(hwnd, msg, wparam, lparam)
        wc.lpfnWndProc = procedure
        self.atom = gui.RegisterClass(wc)
        self.owner = self.new_window()
        self.input_foreground = self.owner
        def position_hidden(hwnd, game, pid, rect, previous):
            self.assertEqual(pid, os.getpid())
            gui.SetWindowLong(hwnd, c.GWL_HWNDPARENT, game)
            gui.SetWindowPos(hwnd, c.HWND_TOPMOST, *rect, c.SWP_NOACTIVATE | c.SWP_NOOWNERZORDER)
            return True
        self.opacity = OpacityControls()
        self.controls = OverlayControls(self.opacity, LayeredSurface, position_hidden, os.getpid(),
                                        foreground=lambda: self.input_foreground,
                                        cursor_visible=lambda: True)
        self.body = self.new_window()
        gui.SetWindowPos(self.body, 0, 700, 70, 480, 300, c.SWP_NOACTIVATE | c.SWP_NOZORDER)
        self.controls.attach_body(self.body)
        self.refresh()

    def new_window(self):
        return self.gui.CreateWindowEx(self.c.WS_EX_NOACTIVATE | self.c.WS_EX_LAYERED | self.c.WS_EX_TOOLWINDOW,
                                       self.atom, "Hidden controls fixture", self.c.WS_POPUP,
                                       0, 0, 0, 0, 0, 0, self.app, None)

    def refresh(self):
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300), time.time() * 1000 + 500)

    def down(self, hwnd, x, y):
        self.gui.SendMessage(hwnd, self.c.WM_LBUTTONDOWN, self.c.MK_LBUTTON, mouse_point(x, y))

    def up(self, hwnd, x, y):
        self.gui.SendMessage(hwnd, self.c.WM_LBUTTONUP, 0, mouse_point(x, y))

    def click(self, hwnd, x, y):
        self.down(hwnd, x, y)
        self.up(hwnd, x, y)

    def hold(self, screen, down=True):
        self.controls.poll_pointer(key_state=lambda _: 0x8000 if down else 0, cursor=lambda: screen)

    def unlock(self):
        self.click(self.controls.windows["toolbar"], 10, 10)
        self.assertFalse(self.controls.state.locked)
        self.refresh()

    def settings(self):
        self.click(self.controls.windows["toolbar"], 46, 10)
        self.refresh()
        return self.controls.windows["settings"]

    def tearDown(self):
        if self.controls is not None:
            handles = list(self.controls.windows.values())
            self.controls.close()
            self.assertTrue(all(not hwnd or not self.gui.IsWindow(hwnd) for hwnd in handles))
        for hwnd in (self.body, self.owner):
            if hwnd and self.gui.IsWindow(hwnd):
                self.gui.DestroyWindow(hwnd)
        self.gui.UnregisterClass(self.atom, self.app)
        self.assertEqual(self.gui.GetForegroundWindow(), self.foreground_before)

    def test_locked_button_survives_multiple_frames_before_native_release(self):
        toolbar = self.controls.windows["toolbar"]
        screen = self.gui.ClientToScreen(toolbar, (10, 10))
        self.down(toolbar, 10, 10)
        # Reproduce the original 0.7.0 guard: `or state.locked` cancels the
        # valid lock-button press as soon as the next frame is polled.
        if self.controls.state.locked:
            self.controls._cancel_capture()
        self.up(toolbar, 10, 10)
        self.assertTrue(self.controls.state.locked)
        # Corrected behavior: the same real HWND receives DOWN, many polling
        # frames while still locked, and finally UP; it unlocks exactly once.
        self.down(toolbar, 10, 10)
        for _ in range(20):
            self.hold(screen)
            self.assertEqual(self.controls.pressed_button, 0)
            self.assertEqual(self.gui.GetCapture(), toolbar)
        self.up(toolbar, 10, 10)
        self.assertFalse(self.controls.state.locked)
        self.assertEqual(self.gui.GetCapture(), 0)
        self.up(toolbar, 10, 10)
        self.assertFalse(self.controls.state.locked)

    def test_idle_poll_never_reads_mouse_or_starts_a_physical_click(self):
        read = Mock(side_effect=AssertionError("idle mouse read"))
        cursor = Mock(side_effect=AssertionError("idle cursor read"))
        with patch("win32api.GetAsyncKeyState", read):
            for _ in range(30):
                self.controls.poll_pointer(cursor=cursor)
        read.assert_not_called()
        cursor.assert_not_called()
        self.assertTrue(self.controls.state.locked)

    def test_native_toolbar_settings_and_shared_sliders(self):
        c, gui = self.c, self.gui
        toolbar = self.controls.windows["toolbar"]
        self.assertTrue(gui.GetWindowLong(self.body, c.GWL_EXSTYLE) & c.WS_EX_TRANSPARENT)
        self.assertFalse(gui.GetWindowLong(toolbar, c.GWL_EXSTYLE) & c.WS_EX_TRANSPARENT)
        self.assertEqual(gui.SendMessage(toolbar, c.WM_MOUSEACTIVATE, 0, 0), c.MA_NOACTIVATE)
        self.click(toolbar, 46, 10)
        self.assertFalse(self.controls.state.settings_open)
        self.unlock()
        self.assertFalse(gui.GetWindowLong(self.body, c.GWL_EXSTYLE) & c.WS_EX_TRANSPARENT)
        settings = self.settings()
        self.assertEqual(gui.GetWindow(settings, c.GW_OWNER), self.owner)
        self.down(settings, 17, 61)
        self.assertEqual(self.opacity.percent, 25)
        self.assertEqual(gui.GetCapture(), settings)
        gui.SendMessage(settings, c.WM_MOUSEMOVE, c.MK_LBUTTON, mouse_point(265, 61))
        self.up(settings, 265, 61)
        self.assertEqual(self.opacity.percent, 100)
        self.opacity.poll(True, 0, lambda key: 0x8000 if key == 0x6d else 0)
        self.assertEqual(self.controls.state.opacity.percent, 95)
        self.click(settings, 265, 112)
        self.assertEqual(self.controls.state.scale, 180)
        self.click(toolbar, 10, 10)
        self.refresh()
        self.assertFalse(self.controls.state.settings_open)
        self.assertFalse(gui.IsWindowVisible(settings))
        self.assertTrue(gui.GetWindowLong(self.body, c.GWL_EXSTYLE) & c.WS_EX_TRANSPARENT)

    def plan_button_point(self):
        toolbar = self.controls.windows["toolbar"]
        height = self.gui.GetClientRect(toolbar)[3]
        return (height + 6) * 2 + height // 2, height // 2

    def test_plan_button_is_unlock_only_and_preserves_view_and_window_size(self):
        toolbar = self.controls.windows["toolbar"]
        button = self.plan_button_point()
        self.assertTrue(self.controls.state.show_plan)
        self.click(toolbar, *button)
        self.assertTrue(self.controls.state.show_plan)
        self.assertIsNone(self.controls.pointer_target)
        self.unlock()
        self.controls.state.iso_angles = (20., -5.)
        self.controls.state.iso_orientation = (.5, .5, .5, .5)
        self.controls.state.iso_zoom = 2.4
        self.controls.state.iso_follow = False
        self.controls.state.iso_anchor = (10., 20., 30.)
        self.controls.state.iso_offset = (.2, -.1)
        before = self.controls.state.iso_viewport()
        rect = self.controls.body_rect
        self.click(toolbar, *button)
        self.assertFalse(self.controls.state.show_plan)
        self.assertEqual(self.controls.state.iso_viewport(), (*before, 6))
        self.refresh()
        self.assertEqual(self.controls.body_rect, rect)
        self.assertEqual(self.controls.state.iso_viewport(), (*before, 6))
        self.click(toolbar, *button)
        self.assertTrue(self.controls.state.show_plan)
        self.assertEqual(self.controls.state.iso_viewport(), before)
        self.click(toolbar, 10, 10)
        self.click(toolbar, *button)
        self.assertTrue(self.controls.state.show_plan)

    def test_plan_preference_survives_unsupported_layout_hide_and_camera_reset(self):
        self.unlock()
        toolbar = self.controls.windows["toolbar"]
        button = self.plan_button_point()
        self.click(toolbar, *button)
        self.assertEqual(self.controls.state.iso_viewport(),
                         (0., 0., 1., True, None, 0., 0., IDENTITY, 6))
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time()*1000+500, can_toggle_plan=False)
        self.click(toolbar, *button)
        self.assertFalse(self.controls.state.show_plan)
        self.assertIsNone(self.controls.pointer_target)
        self.controls.state.iso_orientation = (.5, .5, .5, .5)
        self.controls.state.reset_iso()
        self.assertFalse(self.controls.state.show_plan)
        self.assertEqual(self.controls.state.iso_viewport()[7:], (IDENTITY, 6))
        self.controls.hide()
        self.assertFalse(self.controls.state.show_plan)
        self.refresh()  # Complete noncompact geometry is available again.
        self.click(toolbar, *button)
        self.assertTrue(self.controls.state.show_plan)
        self.assertEqual(len(self.controls.state.iso_viewport()), 7)

    def test_plan_button_respects_cursor_gate_and_capability_change_during_press(self):
        self.unlock()
        toolbar = self.controls.windows["toolbar"]
        button = self.plan_button_point()
        self.controls.cursor_visible = lambda: False
        self.click(toolbar, *button)
        self.assertTrue(self.controls.state.show_plan)
        self.assert_passthrough(toolbar, True)
        self.controls.cursor_visible = lambda: True
        self.controls.poll_pointer()
        self.down(toolbar, *button)
        self.assertEqual(self.controls.pointer_target, "toolbar")
        self.controls.can_toggle_plan = False
        self.up(toolbar, *button)
        self.assertTrue(self.controls.state.show_plan)
        self.assertEqual(self.gui.GetCapture(), 0)
        self.controls.can_toggle_plan = True
        self.click(toolbar, *button)
        self.assertFalse(self.controls.state.show_plan)

    def test_all_three_buttons_toggle_and_last_view_stays_selected(self):
        toolbar = self.controls.windows["toolbar"]
        height = self.gui.GetClientRect(toolbar)[3]
        buttons = [((height + 6) * i + height // 2, height // 2) for i in (2, 3, 4)]
        for button in buttons:
            self.click(toolbar, *button)
        self.assertEqual(self.controls.state.view_mask, 7)
        self.unlock()
        self.controls.state.iso_orientation = (.5, .5, .5, .5)
        self.controls.state.iso_zoom = 2.4
        before_camera = self.controls.state.iso_viewport()[:8]
        for button, expected in zip(buttons, (6, 4, 4)):
            self.click(toolbar, *button)
            self.assertEqual(self.controls.state.view_mask, expected)
            self.assertEqual(self.controls.state.iso_viewport()[:8], before_camera)
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time()*1000+500, available_views=1)
        for button in buttons:
            self.click(toolbar, *button)
        self.assertEqual(self.controls.state.view_mask, 4)
        self.assertEqual(self.controls.state.visible_views(self.controls.available_views), 1)
        self.refresh()
        self.click(toolbar, *buttons[1])
        self.assertEqual(self.controls.state.view_mask, 6)
        self.click(toolbar, *buttons[0])
        self.assertEqual(self.controls.state.view_mask, 7)

    def test_right_pan_uses_only_own_right_button_and_keeps_orientation_and_zoom(self):
        self.unlock()
        sample = {"valid": True, "session_id": "s", "scene": "map", "generation": 1,
                  "sequence": 1, "position": {"x": 100., "y": 20., "z": 300.}}
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time()*1000+500, iso_rect=(260, 50, 200, 160), sample=sample,
                            scene_key=("s", "map"))
        self.controls.observe_player(sample)
        self.controls.state.iso_orientation = (.5, .5, .5, .5)
        self.controls.state.iso_zoom = 2.
        self.controls.state.iso_offset = (.1, -.2)
        self.gui.SendMessage(self.body, self.c.WM_RBUTTONDOWN, self.c.MK_RBUTTON, mouse_point(300, 100))
        self.assertEqual(self.controls.pointer_button, 2)
        self.assertEqual(self.gui.GetCapture(), self.body)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEMOVE, self.c.MK_RBUTTON, mouse_point(340, 132))
        self.assertAlmostEqual(self.controls.state.iso_offset[0], .3)
        self.assertAlmostEqual(self.controls.state.iso_offset[1], 0.)
        self.assertEqual(self.controls.state.iso_anchor, (100., 20., 300.))
        self.assertFalse(self.controls.state.iso_follow)
        self.assertEqual(self.controls.state.iso_orientation, (.5, .5, .5, .5))
        self.assertEqual(self.controls.state.iso_zoom, 2.)
        self.assertIsNone(self.controls.state.position)
        self.up(self.body, 340, 132)  # An unrelated left-up cannot finish a right drag.
        self.assertEqual(self.controls.pointer_button, 2)
        pressed = Mock(return_value=0x8000)
        self.controls.poll_pointer(key_state=pressed, cursor=lambda: (1040, 202))
        pressed.assert_called_once_with(2)
        released = Mock(return_value=0)
        self.controls.poll_pointer(key_state=released, cursor=lambda: (1040, 202))
        released.assert_called_once_with(2)
        self.assertIsNone(self.controls.pointer_target)
        self.assertEqual(self.gui.GetCapture(), 0)
        self.assertEqual(self.controls.body_message(self.body, self.c.WM_RBUTTONUP, 0, mouse_point(340, 132)), 0)
        self.assertIsNone(self.controls.right_release_pending)
        self.controls.poll_pointer(key_state=Mock(side_effect=AssertionError("idle button read")))
        self.assertFalse(self.controls.observe_player(dict(sample, sequence=2)))
        moved = dict(sample, sequence=3, position=dict(sample["position"], x=100.1))
        self.assertTrue(self.controls.observe_player(moved))
        self.assertTrue(self.controls.state.iso_follow)
        self.assertEqual(self.controls.state.iso_offset, (0., 0.))
        self.assertEqual(self.controls.state.iso_orientation, (.5, .5, .5, .5))
        self.assertEqual(self.controls.state.iso_zoom, 2.)

    def test_right_down_outside_model_or_hidden_cursor_never_captures_or_changes_view(self):
        self.unlock()
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time()*1000+500, iso_rect=(260, 50, 200, 160))
        original = self.controls.state.iso_viewport()
        self.assertIsNone(self.controls.body_message(self.body, self.c.WM_RBUTTONDOWN,
                                                     self.c.MK_RBUTTON, mouse_point(40, 100)))
        self.assertIsNone(self.controls.pointer_target)
        self.assertEqual(self.gui.GetCapture(), 0)
        self.controls.cursor_visible = lambda: False
        self.gui.SendMessage(self.body, self.c.WM_RBUTTONDOWN, self.c.MK_RBUTTON, mouse_point(300, 100))
        self.assertIsNone(self.controls.pointer_target)
        self.assertEqual(self.controls.state.iso_viewport(), original)
        self.controls.cursor_visible = lambda: True
        self.gui.SendMessage(self.body, self.c.WM_RBUTTONDOWN, self.c.MK_RBUTTON, mouse_point(300, 100))
        self.assertIsNotNone(self.controls.iso_pan)
        self.controls.cursor_visible = lambda: False
        blocked = Mock(side_effect=AssertionError("hidden cursor queried buttons"))
        self.controls.poll_pointer(key_state=blocked, cursor=blocked)
        self.assertIsNone(self.controls.iso_pan)
        self.assertIsNone(self.controls.right_release_pending)
        self.assertEqual(self.gui.GetCapture(), 0)

    def test_drag_and_native_wheel_with_external_release(self):
        c, gui = self.c, self.gui
        self.unlock()
        self.down(self.body, 80, 80)
        gui.SendMessage(self.body, c.WM_MOUSEMOVE, c.MK_LBUTTON, mouse_point(130, 100))
        self.assertEqual(self.controls.state.position, (750, 90))
        self.hold((850, 180))
        self.assertEqual(self.controls.state.position, (770, 100))
        self.hold((850, 180), down=False)
        self.assertIsNone(self.controls.pointer_target)
        self.assertEqual(gui.GetCapture(), 0)
        self.up(self.body, 150, 110)
        gui.SendMessage(self.body, c.WM_MOUSEWHEEL, 120 << 16, mouse_point(800, 150))
        self.assertEqual(self.controls.state.scale, 105)
        gui.SendMessage(self.body, c.WM_MOUSEWHEEL, 120 << 16, mouse_point(100, 150))
        self.assertEqual(self.controls.state.scale, 105)
        self.controls.cursor_visible = lambda: False
        gui.SendMessage(self.body, c.WM_MOUSEWHEEL, 120 << 16, mouse_point(800, 150))
        self.assertEqual(self.controls.state.scale, 105)

    def test_external_button_release_is_once_and_outside_cancels(self):
        toolbar = self.controls.windows["toolbar"]
        screen = self.gui.ClientToScreen(toolbar, (10, 10))
        self.down(toolbar, 10, 10)
        self.hold(screen, down=False)
        self.assertFalse(self.controls.state.locked)
        self.up(toolbar, 10, 10)
        self.assertFalse(self.controls.state.locked)
        self.down(toolbar, 10, 10)
        self.hold((0, 0), down=False)
        self.up(toolbar, 10, 10)
        self.assertFalse(self.controls.state.locked)

    def test_hidden_cursor_rejects_down_and_cancels_up_before_poll(self):
        toolbar = self.controls.windows["toolbar"]
        self.down(toolbar, 10, 10)
        self.controls.cursor_visible = lambda: False
        self.up(toolbar, 10, 10)  # No polling frame runs before this release.
        self.assertTrue(self.controls.state.locked)
        self.assertIsNone(self.controls.pointer_target)
        self.assertEqual(self.gui.GetCapture(), 0)
        self.click(toolbar, 10, 10)
        self.assertTrue(self.controls.state.locked)
        self.controls.cursor_visible = lambda: True
        self.click(toolbar, 10, 10)
        self.assertFalse(self.controls.state.locked)

    def assert_passthrough(self, hwnd, expected):
        self.assertEqual(bool(self.gui.GetWindowLong(hwnd, self.c.GWL_EXSTYLE)
                              & self.c.WS_EX_TRANSPARENT), expected)

    def test_hidden_cursor_idle_passes_all_windows_and_restores_without_redraw(self):
        self.unlock()
        settings = self.settings()
        toolbar = self.controls.windows["toolbar"]
        self.controls.state.iso_angles = (37., 12.)
        self.controls.state.iso_orientation = (.5, .5, .5, .5)
        self.controls.state.iso_zoom = 2.4
        before = self.controls.state.iso_viewport()
        blocked_read = Mock(side_effect=AssertionError("idle input read"))
        self.controls.cursor_visible = lambda: False
        with patch("win32api.GetAsyncKeyState", blocked_read), patch("win32gui.GetCursorPos", blocked_read):
            self.controls.poll_pointer()
        for hwnd in (self.body, toolbar, settings):
            self.assert_passthrough(hwnd, True)
        self.assertTrue(self.controls.state.settings_open)
        self.assertFalse(self.controls.state.locked)
        self.assertEqual(self.controls.state.iso_viewport(), before)
        # No frame(), repaint, cursor-position change or mouse message is needed
        # to make a previously transparent window interactive again.
        self.controls.cursor_visible = lambda: True
        with patch("win32api.GetAsyncKeyState", blocked_read), patch("win32gui.GetCursorPos", blocked_read):
            self.controls.poll_pointer()
        blocked_read.assert_not_called()
        for hwnd in (self.body, toolbar, settings):
            self.assert_passthrough(hwnd, False)
        self.click(settings, 17, 61)
        self.assertEqual(self.opacity.percent, 25)
        self.click(toolbar, 10, 10)
        self.assertTrue(self.controls.state.locked)
        self.assert_passthrough(self.body, True)

    def test_cursor_hiding_mid_down_or_up_never_captures_or_commits(self):
        toolbar = self.controls.windows["toolbar"]
        self.controls.cursor_visible = Mock(side_effect=[True, False])
        self.down(toolbar, 10, 10)
        self.assertIsNone(self.controls.pointer_target)
        self.assertIsNone(self.controls.capture_window)
        self.assertEqual(self.gui.GetCapture(), 0)
        self.assertTrue(self.controls.state.locked)
        self.controls.cursor_visible = lambda: True
        self.down(toolbar, 10, 10)
        self.assertEqual(self.gui.GetCapture(), toolbar)
        self.controls.cursor_visible = Mock(side_effect=[True, False])
        self.up(toolbar, 10, 10)
        self.assertTrue(self.controls.state.locked)
        self.assertIsNone(self.controls.pointer_target)
        self.assertEqual(self.gui.GetCapture(), 0)
        self.controls.cursor_visible = lambda: True

    def test_locked_toolbar_also_passes_hidden_pointer_and_recovers_without_mouse_exit(self):
        toolbar = self.controls.windows["toolbar"]
        self.controls.cursor_visible = lambda: False
        self.controls.poll_pointer()
        self.assert_passthrough(self.body, True)
        self.assert_passthrough(toolbar, True)
        self.controls.cursor_visible = lambda: True
        self.controls.poll_pointer()
        self.assert_passthrough(self.body, True)
        self.assert_passthrough(toolbar, False)
        self.click(toolbar, 10, 10)
        self.assertFalse(self.controls.state.locked)
        self.assert_passthrough(self.body, False)

    def test_hidden_pointer_cancels_own_capture_but_never_releases_game_capture(self):
        self.unlock()
        settings = self.settings()
        self.down(settings, 150, 61)
        self.assertEqual(self.gui.GetCapture(), settings)
        self.controls.cursor_visible = lambda: False
        blocked_read = Mock(side_effect=AssertionError("hidden pointer button read"))
        self.controls.poll_pointer(key_state=blocked_read, cursor=blocked_read)
        self.assertEqual(self.gui.GetCapture(), 0)
        self.assertIsNone(self.controls.pointer_target)
        self.assertTrue(self.controls.state.settings_open)
        for hwnd in (self.body, *self.controls.windows.values()):
            self.assert_passthrough(hwnd, True)
        self.gui.SetCapture(self.owner)
        self.controls.poll_pointer(key_state=blocked_read, cursor=blocked_read)
        self.assertEqual(self.gui.GetCapture(), self.owner)
        self.controls.cursor_visible = lambda: True
        self.controls.poll_pointer(key_state=blocked_read, cursor=blocked_read)
        self.assertEqual(self.gui.GetCapture(), self.owner)
        self.gui.ReleaseCapture()
        blocked_read.assert_not_called()

    def test_hidden_pointer_recreated_windows_start_passthrough(self):
        self.unlock()
        self.settings()
        self.controls.cursor_visible = lambda: False
        for hwnd in self.controls.windows.values():
            self.gui.DestroyWindow(hwnd)
        self.controls.windows = {"toolbar": None, "settings": None}
        replacement = self.new_window()
        old_body = self.body
        self.body = replacement
        self.controls.attach_body(replacement)
        self.gui.DestroyWindow(old_body)
        self.refresh()
        for hwnd in (self.body, *self.controls.windows.values()):
            self.assert_passthrough(hwnd, True)
        self.controls.cursor_visible = lambda: True
        self.controls.poll_pointer()
        for hwnd in (self.body, *self.controls.windows.values()):
            self.assert_passthrough(hwnd, False)

    def test_hittest_updates_passthrough_before_next_poll_and_rejects_queued_click(self):
        self.unlock()
        settings = self.settings()
        self.controls.cursor_visible = lambda: False
        for hwnd in (self.body, *self.controls.windows.values()):
            hit = self.gui.SendMessage(hwnd, self.c.WM_NCHITTEST, 0, mouse_point(800, 150))
            self.assertEqual(hit, self.c.HTTRANSPARENT)
            self.assert_passthrough(hwnd, True)
        original = self.opacity.percent
        self.click(settings, 17, 61)  # A queued message cannot start a hidden-pointer drag.
        self.assertEqual(self.opacity.percent, original)
        self.assertIsNone(self.controls.pointer_target)
        self.controls.cursor_visible = lambda: True
        for hwnd in (self.body, *self.controls.windows.values()):
            self.assertEqual(self.gui.SendMessage(hwnd, self.c.WM_NCHITTEST, 0, mouse_point(800, 150)),
                             self.c.HTCLIENT)
            self.assert_passthrough(hwnd, False)

    def test_ineligible_or_cursor_query_failure_fails_open_to_game(self):
        import pywintypes
        self.unlock()
        self.settings()
        for reason in ("focus", "stale", "cursor-error"):
            self.input_foreground = self.owner
            self.controls.cursor_visible = lambda: True
            self.refresh()
            if reason == "focus":
                self.input_foreground = 0
            elif reason == "stale":
                self.controls.valid_until = 0
            else:
                self.controls.cursor_visible = Mock(side_effect=pywintypes.error(5, "GetCursorInfo", "Denied"))
            self.controls.poll_pointer()
            for hwnd in (self.body, *self.controls.windows.values()):
                self.assert_passthrough(hwnd, True)
        self.controls.hide()
        for hwnd in (self.body, *self.controls.windows.values()):
            self.assert_passthrough(hwnd, True)

    def test_hide_stale_focus_cancel_transaction_and_clear_capture(self):
        toolbar = self.controls.windows["toolbar"]
        screen = self.gui.ClientToScreen(toolbar, (10, 10))
        for gate in ("hide", "stale", "focus"):
            self.input_foreground = self.owner
            self.refresh()
            self.down(toolbar, 10, 10)
            if gate == "hide":
                self.controls.hide()
            elif gate == "stale":
                self.controls.valid_until = time.time() * 1000 - 1
            else:
                self.input_foreground = 0
            self.hold(screen)
            self.assertIsNone(self.controls.pointer_target)
            self.assertEqual(self.gui.GetCapture(), 0)
            self.input_foreground = self.owner
            self.refresh()
            self.up(toolbar, 10, 10)
            self.assertTrue(self.controls.state.locked)

    def test_capturechanged_does_not_release_new_sibling_or_foreign_capture(self):
        toolbar = self.controls.windows["toolbar"]
        self.down(toolbar, 10, 10)
        self.gui.SetCapture(self.body)  # Real capture transition between own test HWNDs.
        self.assertEqual(self.gui.GetCapture(), self.body)
        self.assertIsNone(self.controls.pointer_target)
        self.controls.hide()
        self.assertEqual(self.gui.GetCapture(), self.body)
        self.gui.ReleaseCapture()
        self.gui.SetCapture(self.owner)
        self.controls.hide()
        self.assertEqual(self.gui.GetCapture(), self.owner)
        self.gui.ReleaseCapture()

    def test_size_slider_origin_fixed_across_resize_and_client_move(self):
        self.unlock()
        self.controls.state.position = (10, 10)
        def frame(client, rect):
            self.controls.frame(self.owner, client, rect, time.time() * 1000 + 500)
        frame((0, 0, 1280, 720), (10, 10, 480, 300))
        self.click(self.controls.windows["toolbar"], 46, 10)
        frame((0, 0, 1280, 720), (10, 10, 480, 300))
        original = self.controls.settings_rect
        settings = self.controls.windows["settings"]
        self.down(settings, 180, 112)
        selected = self.controls.state.scale
        frame((0, 0, 1280, 720), (10, 10, 672, 420))
        self.hold((original[0] + 180, original[1] + 112))
        self.assertEqual(self.controls.settings_rect, original)
        self.assertEqual(self.controls.state.scale, selected)
        self.up(settings, 180, 112)
        frame((100, 50, 1280, 720), (110, 60, 672, 420))
        self.assertEqual(self.controls.settings_rect[:2], (original[0] + 100, original[1] + 50))

    def test_owner_replacement_recreates_windows_and_hide_preserves_manual_state(self):
        self.unlock()
        self.settings()
        self.controls.state.slash_down = True
        self.controls.hide()
        self.assertTrue(self.controls.state.slash_down)
        self.assertFalse(self.controls.state.settings_open)
        self.refresh()
        old = list(self.controls.windows.values())
        self.gui.DestroyWindow(self.owner)
        self.assertTrue(all(not self.gui.IsWindow(hwnd) for hwnd in old))
        self.owner = self.new_window()
        self.input_foreground = self.owner
        self.controls.state.settings_open = True
        self.refresh()
        for hwnd in self.controls.windows.values():
            self.assertTrue(self.gui.IsWindow(hwnd))
            self.assertEqual(self.gui.GetWindow(hwnd, self.c.GW_OWNER), self.owner)

    def test_source_has_no_raw_input_registration_or_idle_mouse_subscription(self):
        from pathlib import Path
        source = (Path(__file__).resolve().parents[1] / "overlay_controls.py").read_text(encoding="utf-8")
        self.assertNotIn("RegisterRawInputDevices", source)
        self.assertNotIn("GetRawInputData", source)
        self.assertNotIn("WM_INPUT", source)
        self.assertNotIn("VK_MENU", source)

    def test_iso_native_orbit_zoom_and_double_click_restore_follow(self):
        self.unlock()
        sample = {"position": {"x": 100, "y": 20, "z": 300}}
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time() * 1000 + 500, iso_rect=(260, 50, 200, 160),
                            sample=sample, scene_key=("session", 1, "map"))
        self.down(self.body, 300, 100)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEMOVE, self.c.MK_LBUTTON, mouse_point(340, 120))
        self.up(self.body, 340, 120)
        self.assertNotEqual(self.controls.state.iso_orientation, IDENTITY)
        self.assertAlmostEqual(sum(value**2 for value in self.controls.state.iso_orientation), 1.)
        self.assertEqual(self.controls.state.iso_viewport()[7], self.controls.state.iso_orientation)
        self.assertEqual(self.controls.state.iso_anchor, (100, 20, 300))
        self.assertFalse(self.controls.state.iso_follow)
        self.assertIsNone(self.controls.state.position)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEWHEEL, 120 << 16, mouse_point(1000, 170))
        self.assertGreater(self.controls.state.iso_zoom, 1.)
        self.assertEqual(self.controls.state.scale, 100)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEWHEEL, 120 << 16, mouse_point(780, 150))
        self.assertEqual(self.controls.state.scale, 105)
        self.gui.SendMessage(self.body, self.c.WM_LBUTTONDBLCLK, self.c.MK_LBUTTON, mouse_point(300, 100))
        self.assertEqual(self.controls.state.iso_viewport(), (0., 0., 1., True, None, 0., 0.))
        self.assertEqual(self.gui.GetCapture(), 0)

    def test_iso_free_anchor_survives_player_motion_and_new_scene_only_reanchors(self):
        self.unlock()
        first = {"position": {"x": 1, "y": 2, "z": 3}}
        self.controls.map_context(("session", "first"), first)
        self.controls.state.freeze_iso(self.controls.iso_position)
        self.controls.state.iso_angles = (30., -10.)
        self.controls.state.iso_orientation = (.5, .5, .5, .5)
        self.controls.state.iso_zoom = 1.6
        self.controls.state.iso_offset = (.2, -.3)
        moved = {"position": {"x": 40, "y": 2, "z": 50}}
        self.controls.map_context(("session", "first"), moved)
        self.assertEqual(self.controls.state.iso_anchor, (1, 2, 3))
        self.assertEqual(self.controls.state.iso_angles, (30., -10.))
        self.controls.map_context(("session", "second"), None)
        self.assertTrue(self.controls.iso_reanchor)
        self.controls.map_context(("session", "second"), moved)
        self.assertEqual(self.controls.state.iso_viewport(),
                         (30., -10., 1.6, False, (40, 2, 50), 0., 0., (.5, .5, .5, .5)))

    def test_native_wheel_preserves_cursor_point_and_uses_the_displayed_anchor(self):
        self.unlock()
        key = ("session", "first")
        displayed = {"position": {"x": 100, "y": 20, "z": 300}}
        latest = {"position": {"x": 120, "y": 25, "z": 330}}
        self.controls.map_context(key, latest)
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time()*1000+500, iso_rect=(260, 50, 200, 160), sample=displayed, scene_key=key)
        self.controls.state.iso_angles = (20., 10.)
        self.controls.state.iso_offset = (.05, -.02)
        screen = (1120, 190)
        x, y, w, h = self.controls.iso_rect
        point = ((screen[0]-x)/w-.5, (screen[1]-y)/h-.54)
        before = self.controls.state.iso_viewport()
        relative = tuple((point[i]-before[5+i])/before[2] for i in (0, 1))
        self.gui.SendMessage(self.body, self.c.WM_MOUSEWHEEL, 120 << 16, mouse_point(*screen))
        after = self.controls.state.iso_viewport()
        self.assertEqual(after[4], (100, 20, 300))
        self.assertEqual(after[:2], before[:2])
        for i in (0, 1):
            self.assertAlmostEqual(after[5+i]+after[2]*relative[i], point[i])
        self.assertFalse(after[3])

    def test_manual_view_persists_through_lock_menu_generation_floor_and_partial_upgrade(self):
        self.unlock()
        key = ("session", "first")
        sample = {"position": {"x": 1, "y": 2, "z": 3}, "generation": 1, "tier": None}
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time()*1000+500, iso_rect=(260, 50, 200, 160), sample=sample, scene_key=key)
        self.down(self.body, 300, 100)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEMOVE, self.c.MK_LBUTTON, mouse_point(340, 120))
        self.up(self.body, 340, 120)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEWHEEL, 120 << 16, mouse_point(1120, 190))
        view = self.controls.state.iso_viewport()
        self.click(self.controls.windows["toolbar"], 10, 10)
        self.assertTrue(self.controls.state.locked)
        self.assertEqual(self.controls.state.iso_viewport(), view)
        self.controls.hide()  # Menu / focus / manual hide all use this path.
        self.assertEqual(self.controls.state.iso_viewport(), view)
        for changed in (dict(sample, generation=2), dict(sample, tier=18), dict(sample, geometry_ready=True)):
            self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                                time.time()*1000+500, iso_rect=(260, 50, 200, 160), sample=changed, scene_key=key)
            self.assertEqual(self.controls.state.iso_viewport(), view)
        self.click(self.controls.windows["toolbar"], 10, 10)
        self.gui.SendMessage(self.body, self.c.WM_LBUTTONDBLCLK, self.c.MK_LBUTTON, mouse_point(300, 100))
        self.assertEqual(self.controls.state.iso_viewport(), (0., 0., 1., True, None, 0., 0.))

    def test_cursor_zoom_uses_scaled_preview_hit_rectangle(self):
        self.unlock()
        self.controls.frame(self.owner, (0, 0, 1920, 1080), (10, 10, 1620, 1012),
                            time.time()*1000+500, iso_rect=(756, 148, 810, 360),
                            sample={"position": {"x": 1, "y": 2, "z": 3}}, scene_key=("s", "map"))
        # Pick 75% across / 25% down the actual displayed ISO (not its pending
        # native layout, whose top would be at 82px instead of 148px).
        x, y, w, h = self.controls.iso_rect
        screen = (round(x+w*.75), round(y+h*.25))
        point = ((screen[0]-x)/w-.5, (screen[1]-y)/h-.54)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEWHEEL, 120 << 16, mouse_point(*screen))
        self.assertAlmostEqual(self.controls.state.iso_offset[0], point[0]*(1-1.12))
        self.assertAlmostEqual(self.controls.state.iso_offset[1], point[1]*(1-1.12))

    def test_iso_orbit_crosses_vertical_and_full_turn_without_limits_or_window_motion(self):
        self.unlock()
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time() * 1000 + 500, iso_rect=(260, 50, 200, 160),
                            sample={"position": {"x": 1, "y": 2, "z": 3}}, scene_key="first")
        self.down(self.body, 300, 100)
        # A full view height is a 180-degree rotation, not a capped pitch.
        self.hold((1000, 330))
        half_turn = self.controls.state.iso_orientation
        self.assertAlmostEqual(abs(half_turn[1]), 1.)
        self.assertAlmostEqual(half_turn[0], 0.)
        self.hold((1000, 490))
        full_turn = self.controls.state.iso_orientation
        self.assertAlmostEqual(abs(full_turn[0]), 1.)
        self.assertAlmostEqual(sum(value**2 for value in full_turn[1:]), 0.)
        self.hold((1000, 570))
        beyond_turn = self.controls.state.iso_orientation
        self.assertNotEqual(beyond_turn, half_turn)
        self.assertNotEqual(beyond_turn, full_turn)
        self.assertAlmostEqual(sum(value**2 for value in beyond_turn), 1.)
        self.assertIsNone(self.controls.state.position)
        self.controls.hide()
        self.assertIsNone(self.controls.iso_drag)

    def test_second_drag_starts_from_the_preserved_inverted_orientation(self):
        self.unlock()
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time()*1000+500, iso_rect=(260, 50, 200, 160),
                            sample={"position": {"x": 1, "y": 2, "z": 3}}, scene_key="first")
        self.down(self.body, 300, 100)
        self.hold((1000, 330))
        self.up(self.body, 300, 260)
        inverted = self.controls.state.iso_orientation
        self.down(self.body, 300, 100)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEMOVE, self.c.MK_LBUTTON, mouse_point(340, 100))
        self.up(self.body, 340, 100)
        self.assertEqual(self.controls.state.iso_orientation, drag_orientation(inverted, 40, 0, 200, 160))
        self.assertNotEqual(self.controls.state.iso_orientation, drag_orientation(IDENTITY, 40, 0, 200, 160))
        self.assertIsNone(self.controls.state.position)

    @staticmethod
    def player(x, sequence, generation=1):
        return {"valid": True, "session_id": "move", "scene": "map", "generation": generation,
                "sequence": sequence, "position": {"x": x, "y": 20., "z": 300.}}

    def manual_movement_view(self):
        self.unlock()
        latest, displayed = self.player(101., 10), self.player(100., 9)
        self.controls.latest_sample = Mock(return_value=latest)
        self.controls.map_context(("move", "map"), latest, displayed=False)
        self.controls.observe_player(latest)
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time()*1000+500, iso_rect=(260, 50, 200, 160),
                            sample=displayed, scene_key=("move", "map"))
        self.controls.state.iso_angles = (30., 10.)
        self.controls.state.iso_orientation = (.5, .5, .5, .5)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEWHEEL, 120 << 16, mouse_point(1120, 190))
        return latest

    def test_actual_motion_resumes_center_follow_without_restoring_angles_or_zoom(self):
        latest = self.manual_movement_view()
        view = self.controls.state.iso_viewport()
        self.assertEqual(view[4], (100., 20., 300.))  # Anchor belongs to displayed pixels.
        self.assertEqual(self.controls.movement_baseline, (101., 20., 300.))  # Movement starts at latest data.
        self.assertFalse(self.controls.observe_player(latest))
        for index, x in enumerate((101.005, 100.995, 101.02), 11):
            self.assertFalse(self.controls.observe_player(self.player(x, index)))
            self.assertEqual(self.controls.state.iso_viewport(), view)
        self.assertTrue(self.controls.observe_player(self.player(101.045, 14)))
        after = self.controls.state.iso_viewport()
        self.assertEqual(after[:3], view[:3])
        self.assertEqual(after[3:7], (True, None, 0., 0.))
        self.assertEqual(after[7], view[7])

    def test_movement_during_held_gesture_waits_for_release_then_new_displacement(self):
        self.manual_movement_view()
        self.down(self.body, 300, 100)
        self.gui.SendMessage(self.body, self.c.WM_MOUSEMOVE, self.c.MK_LBUTTON, mouse_point(320, 110))
        self.assertFalse(self.controls.observe_player(self.player(102., 11)))
        self.assertFalse(self.controls.state.iso_follow)
        self.controls.latest_sample.return_value = self.player(102.5, 12)
        self.up(self.body, 320, 110)
        self.assertFalse(self.controls.observe_player(self.player(102., 11)))  # Older queued sample cannot look like motion.
        self.assertFalse(self.controls.observe_player(self.player(102.5, 12)))
        self.assertFalse(self.controls.state.iso_follow)
        self.assertTrue(self.controls.observe_player(self.player(102.55, 13)))

    def test_hidden_menu_and_invalid_gaps_keep_baseline_and_detect_movement(self):
        self.manual_movement_view()
        view = self.controls.state.iso_viewport()
        self.controls.hide()
        self.assertFalse(self.controls.observe_player({"valid": False}))
        self.assertFalse(self.controls.observe_player(self.player(101., 11)))
        self.assertEqual(self.controls.state.iso_viewport(), view)
        # A->B->A while hidden: following remains armed after the first actual move.
        self.assertTrue(self.controls.observe_player(self.player(103., 12)))
        self.controls.observe_player(self.player(101., 13))
        self.assertTrue(self.controls.state.iso_follow)
        self.assertEqual(self.controls.state.iso_viewport()[:3], view[:3])
        self.assertEqual(self.controls.state.iso_viewport()[7], view[7])

    def test_same_scene_generation_change_keeps_baseline_but_accepts_new_sequence(self):
        self.manual_movement_view()
        view = self.controls.state.iso_viewport()
        self.assertFalse(self.controls.observe_player(self.player(101., 1, generation=2)))
        self.assertEqual(self.controls.state.iso_viewport(), view)
        self.assertFalse(self.controls.observe_player(self.player(100., 11, generation=1)))
        self.assertTrue(self.controls.observe_player(self.player(103., 1, generation=3)))
        self.assertEqual(self.controls.state.iso_viewport()[:3], view[:3])
        self.assertEqual(self.controls.state.iso_viewport()[7], view[7])

    def test_edge_badge_native_click_only_resumes_follow_and_wheel_still_zooms_map(self):
        latest = self.manual_movement_view()
        self.controls.frame(self.owner, (0, 0, 1280, 720), (700, 70, 480, 300),
                            time.time()*1000+500, iso_rect=(260, 50, 200, 160),
                            edge_rect=(350, 100, 80, 24), sample=latest, scene_key=("move", "map"))
        before = self.controls.state.iso_viewport()
        self.gui.SendMessage(self.body, self.c.WM_MOUSEWHEEL, 120 << 16, mouse_point(1070, 180))
        self.assertEqual(self.controls.state.scale, 100)
        self.assertGreater(self.controls.state.iso_zoom, before[2])
        view = self.controls.state.iso_viewport()
        self.down(self.body, 370, 110)
        self.assertEqual(self.controls.pointer_target, "recenter")
        self.up(self.body, 370, 110)
        self.assertEqual(self.controls.state.iso_viewport()[:3], view[:3])
        self.assertEqual(self.controls.state.iso_viewport()[3:7], (True, None, 0., 0.))
        self.assertEqual(self.controls.state.iso_viewport()[7], view[7])


if __name__ == "__main__":
    unittest.main()
