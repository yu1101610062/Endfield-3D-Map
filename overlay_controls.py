"""Session-owned HUD controls using messages delivered to their own windows."""
from __future__ import annotations

import math
import time

from map_orbit import IDENTITY, drag_orientation, effective_view_mask

def signed_word(value):
    value &= 0xffff
    return value - 0x10000 if value & 0x8000 else value


def point_from_message(value):
    return signed_word(value), signed_word(value >> 16)


class OverlayState:
    def __init__(self, opacity):
        self.opacity = opacity
        self.locked = True
        self.settings_open = False
        self.manual_visible = True
        self.view_mask = 7
        self.scale = 100
        self.position = None
        self.slash_down = False
        self.resume_visibility = False
        self.wheel_remainder = 0
        self.iso_angles = (0., 0.)
        self.iso_orientation = IDENTITY
        self.iso_zoom = 1.
        self.iso_follow = True
        self.iso_anchor = None
        self.iso_offset = (0., 0.)
        self.iso_wheel_remainder = 0

    def poll_visibility(self, eligible, key_state=None):
        if not eligible:
            # Do not turn a held key into a fresh press when returning from a menu
            # or another application. Re-establish the key baseline on resume.
            self.resume_visibility = True
            return False
        if key_state is None:
            import win32api
            key_state = win32api.GetAsyncKeyState
        down = bool(key_state(0x6f) & 0x8000)  # VK_DIVIDE, independent of NumLock.
        if self.resume_visibility:
            self.slash_down, self.resume_visibility = down, False
            return False
        changed = down and not self.slash_down
        self.slash_down = down
        if changed:
            self.manual_visible = not self.manual_visible
        return changed

    def toggle_lock(self):
        self.locked = not self.locked
        self.wheel_remainder = 0
        if self.locked:
            self.settings_open = False

    def set_scale(self, value):
        self.scale = max(60, min(180, round(value / 5) * 5))

    def set_opacity(self, value):
        self.opacity.percent = max(25, min(100, round(value / 5) * 5))
        # The open settings panel already shows this percentage; do not repaint
        # the full map for a second copy of the same slider feedback.

    def iso_viewport(self):
        legacy = (*self.iso_angles, self.iso_zoom, self.iso_follow, self.iso_anchor, *self.iso_offset)
        if self.view_mask != 7:
            return (*legacy, self.iso_orientation, self.view_mask)
        return legacy if self.iso_orientation == IDENTITY else (*legacy, self.iso_orientation)

    @property
    def show_plan(self):
        return bool(self.view_mask & 1)

    @show_plan.setter
    def show_plan(self, visible):
        self.view_mask = ((self.view_mask | 1) if visible else (self.view_mask & ~1)) or 6

    def visible_views(self, available=7):
        return effective_view_mask(self.iso_viewport(), available)

    def toggle_view(self, bit, available=7):
        if self.locked or not available & bit:
            return False
        current = self.visible_views(available)
        selected = current ^ bit
        if not selected:
            return False  # Numpad / is the explicit whole-window hide command.
        self.view_mask = (self.view_mask & ~available) | selected
        return True

    def freeze_iso(self, position):
        if self.iso_follow:
            self.iso_anchor = position
            self.iso_follow = False

    def reset_iso(self):
        self.iso_angles, self.iso_zoom, self.iso_follow, self.iso_anchor = (0., 0.), 1., True, None
        self.iso_orientation = IDENTITY
        self.iso_offset = (0., 0.)
        self.iso_wheel_remainder = 0

    def resume_follow(self):
        self.iso_follow, self.iso_anchor, self.iso_offset = True, None, (0., 0.)

    def zoom_iso(self, delta, position, point=(0., 0.)):
        self.iso_wheel_remainder += delta
        steps = math.trunc(self.iso_wheel_remainder / 120)
        self.iso_wheel_remainder -= steps * 120
        if steps:
            self.freeze_iso(position)
            previous = self.iso_zoom
            self.iso_zoom = max(.5, min(4., self.iso_zoom * 1.12 ** steps))
            ratio = self.iso_zoom / previous
            self.iso_offset = tuple(point[i] - ratio*(point[i]-self.iso_offset[i]) for i in (0, 1))

    def wheel(self, delta):
        if self.locked:
            return
        self.wheel_remainder += delta
        steps = math.trunc(self.wheel_remainder / 120)
        self.wheel_remainder -= steps * 120
        self.set_scale(self.scale + steps * 5)

    def panel_width(self, client, compact):
        width, height = client[2:]
        automatic = min(width - 24, 520 if compact else 900,
                        max(280, round(width * (.27 if compact else .37))))
        return max(1, min(width - 8, round(automatic * self.scale / 100)))

    def layout(self, client, size):
        left, top, width, height = client
        w, h = size
        x, y = self.position if self.position is not None else (width - w - 12, round(height * .1))
        x = max(0, min(max(0, width - w), x))
        y = max(0, min(max(0, height - h), y))
        if self.position is not None:
            self.position = (x, y)
        return left + x, top + y, w, h


def toolbar_size(width):
    button = max(26, round(34 * min(1., width / 960)))
    return button * 5 + 24, button


def toolbar_button(x, height):
    return min(4, max(0, int((x + 3) // (height + 6))))


class OverlayControls:
    def __init__(self, opacity, surface_factory, place_window, owner_pid, *, foreground=None,
                 cursor_visible=None, latest_sample=None):
        import win32api
        import win32con as c
        import win32gui as gui
        self.state = OverlayState(opacity)
        self.surface_factory, self.place_window, self.owner_pid = surface_factory, place_window, owner_pid
        self.foreground = foreground or gui.GetForegroundWindow
        self.cursor_visible = cursor_visible or (lambda: bool(gui.GetCursorInfo()[0] & 1))
        self.latest_sample = latest_sample
        self.body = self.game = None
        self.client = self.body_rect = None
        self.active = False
        self.input_enabled = False
        self.can_toggle_plan = True
        self.available_views = 7
        self.valid_until = 0
        self.drag = self.slider = None
        self.pressed_button = None
        self.pointer_target = None
        self.pointer_button = None
        self.right_release_pending = None
        self.iso_drag = None
        self.iso_pan = None
        self.iso_rect = None
        self.iso_position = None
        self.iso_scene = None
        self.iso_reanchor = False
        self.movement_position = self.movement_baseline = self.movement_identity = None
        self.movement_sequence = None
        self.edge_rect = self.pressed_rect = None
        self.capture_window = None
        self.windows = {"toolbar": None, "settings": None}
        self.surfaces = {kind: surface_factory() for kind in self.windows}
        self.last = {}
        self.last_rect = {}
        self.settings_rect = None
        self.settings_anchor = None
        self.app = win32api.GetModuleHandle(None)
        self.wc = gui.WNDCLASS()
        self.wc.hInstance = self.app
        self.wc.lpszClassName = f"EndfieldMapControls{id(self)}"
        self.wc.lpfnWndProc = self._procedure
        self.atom = gui.RegisterClass(self.wc)
        self.style = c.WS_EX_NOACTIVATE | c.WS_EX_TOOLWINDOW | c.WS_EX_LAYERED | c.WS_EX_TRANSPARENT

    def attach_body(self, hwnd):
        self.body = hwnd
        self._apply_lock()

    def _apply_lock(self):
        self.sync_input_gate()

    @staticmethod
    def _set_passthrough(hwnd, passthrough):
        import win32con as c
        import win32gui as gui
        if not hwnd or not gui.IsWindow(hwnd):
            return
        old = gui.GetWindowLong(hwnd, c.GWL_EXSTYLE)
        new = old | c.WS_EX_TRANSPARENT if passthrough else old & ~c.WS_EX_TRANSPARENT
        if old != new:
            gui.SetWindowLong(hwnd, c.GWL_EXSTYLE, new)
            gui.SetWindowPos(hwnd, 0, 0, 0, 0, 0,
                             c.SWP_NOMOVE | c.SWP_NOSIZE | c.SWP_NOZORDER | c.SWP_NOACTIVATE | c.SWP_FRAMECHANGED)

    def sync_input_gate(self, cursor_visible=None):
        import pywintypes
        # GetCursorInfo only observes visibility. Unlike key/button polling it
        # cannot consume the game's input state. This must also run while idle,
        # since a transparent window receives no mouse message to restore it.
        try:
            enabled = self._eligible() and bool((cursor_visible or self.cursor_visible)())
        except pywintypes.error:
            enabled = False
        self.input_enabled = enabled
        if not enabled:
            self._cancel_capture()
        # HTTRANSPARENT alone only searches windows in the same thread. The
        # layered-window style lets Windows route directly to the game process.
        self._set_passthrough(self.body, not enabled or self.state.locked)
        for kind, hwnd in self.windows.items():
            self._set_passthrough(hwnd, not enabled or
                                  (kind == "settings" and (self.state.locked or not self.state.settings_open)))
        return enabled

    def _eligible(self):
        return (self.active and self.state.manual_visible and self.game is not None
                and self.foreground() == self.game and time.time() * 1000 <= self.valid_until)

    def _cancel_capture(self, *, release=True, preserve_right_release=False):
        import win32gui as gui
        pending = self.right_release_pending if preserve_right_release else None
        self.right_release_pending = None
        captured, self.capture_window = self.capture_window, None
        self.drag = self.slider = self.pressed_button = None
        self.iso_drag = None
        self.iso_pan = None
        self.pointer_target = None
        self.pointer_button = None
        self.pressed_rect = None
        if release and captured and gui.GetCapture() == captured:
            gui.ReleaseCapture()
        # ReleaseCapture can synchronously send WM_CAPTURECHANGED. Restore only
        # the completion of our own right-button gesture, not a cancelled one.
        self.right_release_pending = pending

    def hide(self):
        import win32con as c
        import win32gui as gui
        self.active = False
        self.edge_rect = None
        self.state.settings_open = False
        self.settings_anchor = None
        self._cancel_capture()
        self.sync_input_gate()
        self.last_rect.clear()
        for hwnd in self.windows.values():
            if hwnd and gui.IsWindow(hwnd):
                gui.ShowWindow(hwnd, c.SW_HIDE)

    def _window(self, kind):
        import win32con as c
        import win32gui as gui
        hwnd = self.windows[kind]
        if not hwnd or not gui.IsWindow(hwnd):
            title = "地图工具栏" if kind == "toolbar" else "地图设置"
            hwnd = gui.CreateWindowEx(self.style, self.atom, title, c.WS_POPUP,
                                      0, 0, 0, 0, 0, 0, self.app, None)
            self.windows[kind] = hwnd
            self.last.pop(kind, None)
            self.last_rect.pop(kind, None)
            self.sync_input_gate()
        return hwnd

    def _draw(self, kind, size):
        from PIL import Image, ImageDraw
        from quarry_renderer import font
        w, h = size
        image = Image.new("RGBA", size, (11, 18, 21, 238))
        draw = ImageDraw.Draw(image)
        edge, text, accent = (108, 125, 129, 235), (224, 233, 232, 255), (255, 220, 66, 255)
        draw.rectangle((0, 0, w - 1, h - 1), outline=edge)
        if kind == "toolbar":
            button = h
            for index in range(1, 5):
                divider = index * (button + 6) - 4
                draw.line((divider, 3, divider, h - 4), fill=edge)
            # Draw icons explicitly; system emoji fonts need not be installed.
            cx, cy = button // 2, h // 2
            color = accent if self.state.locked else text
            draw.rectangle((cx - 6, cy - 1, cx + 6, cy + 8), outline=color, width=2)
            dx = 4 if not self.state.locked else 0
            draw.arc((cx - 5 + dx, cy - 9, cx + 5 + dx, cy + 3), 180, 360, fill=color, width=2)
            cx = button + 6 + button // 2
            color = edge if self.state.locked else text
            for angle in range(0, 360, 45):
                a = math.radians(angle)
                draw.line((cx + math.cos(a) * 5, cy + math.sin(a) * 5,
                           cx + math.cos(a) * 9, cy + math.sin(a) * 9), fill=color, width=2)
            draw.ellipse((cx - 6, cy - 6, cx + 6, cy + 6), outline=color, width=2)
            draw.ellipse((cx - 2, cy - 2, cx + 2, cy + 2), outline=color)
            selected = self.state.visible_views(self.available_views)
            for index, (bit, caption) in enumerate(((1, "俯视"), (2, "立体"), (4, "剖面")), 2):
                cx = (button + 6) * index + button // 2
                enabled = not self.state.locked and bool(self.available_views & bit)
                color = edge if not enabled else accent if selected & bit else text
                draw.text((cx, cy - 1), caption, font=font(11, "bold"), fill=color, anchor="mm")
                draw.line((cx - 7, h - 4, cx + 7, h - 4),
                          fill=accent if enabled and selected & bit else edge, width=2)
        else:
            face, small = font(13, "bold"), font(11)
            draw.text((12, 9), "地图设置", font=face, fill=text)
            draw.text((w - 23, 8), "×", font=face, fill=text)
            for name, label, value, minimum, maximum, y in self._sliders():
                draw.text((14, y - 22), label, font=small, fill=text)
                draw.text((w - 51, y - 22), f"{value}%", font=small, fill=accent)
                x0, x1 = 17, w - 19
                knob = round(x0 + (x1 - x0) * (value - minimum) / (maximum - minimum))
                draw.line((x0, y, x1, y), fill=edge, width=3)
                draw.line((x0, y, knob, y), fill=accent, width=3)
                draw.rectangle((knob - 3, y - 6, knob + 3, y + 6), fill=accent)
            draw.text((14, h - 20), "至少保留一图 · 小键盘 / 隐藏全部", font=font(10), fill=(157, 173, 178, 255))
        return image

    def _sliders(self):
        return (("opacity", "不透明度", self.state.opacity.percent, 25, 100, 61),
                ("scale", "窗口大小", self.state.scale, 60, 180, 112))

    def _show(self, kind, rect):
        hwnd = self._window(kind)
        key = (rect[2:], self.state.locked,
               (self.state.opacity.percent, self.state.scale) if kind == "settings"
               else (self.state.view_mask, self.available_views))
        uploaded = self.last.get(kind) != key
        if uploaded:
            self.surfaces[kind].upload(self._draw(kind, rect[2:]))
            self.last[kind] = key
        if uploaded or self.last_rect.get(kind) != rect:
            self.surfaces[kind].present(hwnd, rect[:2], 100)
        self.place_window(hwnd, self.game, self.owner_pid, rect, self.last_rect.get(kind))
        self.last_rect[kind] = rect

    def map_context(self, scene_key, sample, *, displayed=True):
        if scene_key is not None and scene_key != self.iso_scene:
            self._cancel_capture()
            self.iso_scene = scene_key
            self.iso_reanchor = not self.state.iso_follow
            self.state.iso_offset = (0., 0.)
            self.movement_baseline = None
        if sample is not None:
            position = sample["position"]
            xyz = tuple(position[axis] for axis in ("x", "y", "z"))
            if displayed:
                self.iso_position = xyz
            if self.iso_reanchor:
                self.state.iso_anchor = xyz
                self.iso_reanchor = False

    @staticmethod
    def _movement_record(sample):
        if not sample or sample.get("valid", True) is not True:
            return None
        try:
            position = tuple(float(sample["position"][axis]) for axis in "xyz")
        except (KeyError, TypeError, ValueError):
            return None
        if not all(math.isfinite(value) for value in position):
            return None
        identity = tuple(sample.get(key) for key in ("session_id", "generation", "scene"))
        sequence = sample.get("sequence")
        return position, identity, sequence if type(sequence) is int else None

    def _arm_movement(self):
        # Called only by our own mouse transactions. The latest game sample is
        # distinct from the older displayed position used as the zoom anchor.
        fresh = self.latest_sample() if self.latest_sample is not None else None
        record = self._movement_record(fresh)
        if record is not None:
            position, identity, sequence = record
            previous = self.movement_identity
            stale_generation = (previous is not None and (identity[0], identity[2]) == (previous[0], previous[2])
                                and type(identity[1]) is int and type(previous[1]) is int and identity[1] < previous[1])
            if not stale_generation and (identity != previous or sequence is None or self.movement_sequence is None
                                         or sequence >= self.movement_sequence):
                self.movement_position, self.movement_identity, self.movement_sequence = position, identity, sequence
        self.movement_baseline = self.movement_position

    def observe_player(self, sample):
        record = self._movement_record(sample)
        if record is None:
            return False
        position, identity, sequence = record
        changed = identity != self.movement_identity
        previous = self.movement_identity
        world_changed = previous is None or (identity[0], identity[2]) != (previous[0], previous[2])
        if (not world_changed and type(identity[1]) is int and type(previous[1]) is int
                and identity[1] < previous[1]):
            return False
        if not changed and sequence is not None and self.movement_sequence is not None and sequence <= self.movement_sequence:
            return False
        self.movement_position, self.movement_identity, self.movement_sequence = position, identity, sequence
        if (world_changed or self.movement_baseline is None
                or self.state.iso_follow or self.pointer_target is not None):
            self.movement_baseline = position
            return False
        # Accumulate real world motion; do not use a screen-pixel threshold or
        # a timer that could undo a stationary user's zoom/rotation.
        if sum((value-base)**2 for value, base in zip(position, self.movement_baseline)) >= .04**2:
            self.state.resume_follow()
            self.movement_baseline = position
            return True
        return False

    def frame(self, game, client, rect, valid_until, *, restack=False, iso_rect=None,
              sample=None, scene_key=None, edge_rect=None, can_toggle_plan=True, available_views=None):
        import win32con as c
        import win32gui as gui
        self.game, self.client, self.body_rect, self.valid_until = game, client, rect, valid_until
        self.can_toggle_plan = can_toggle_plan
        self.available_views = ((available_views & 7) or 1) if available_views is not None else (7 if can_toggle_plan else 1)
        self.map_context(scene_key, sample)
        self.iso_rect = (rect[0] + iso_rect[0], rect[1] + iso_rect[1], *iso_rect[2:]) if iso_rect else None
        self.edge_rect = (rect[0] + edge_rect[0], rect[1] + edge_rect[1], *edge_rect[2:]) if edge_rect else None
        self.active = True
        if not self._eligible():
            self.hide()
            return
        self._apply_lock()
        if restack:
            # The body may just have recovered topmost with identical bounds.
            # Its interactive siblings must be raised above it in that case too.
            self.last_rect.clear()
        x, y, w, h = rect
        tw, th = toolbar_size(w)
        tx, ty = x + w - tw - 6, y + max(4, round(8 * min(1., w / 960)))
        self._show("toolbar", (tx, ty, tw, th))
        if self.state.settings_open and not self.state.locked:
            sw, sh = min(284, client[2]), min(154, client[3])
            if self.settings_anchor is None:
                self.settings_anchor = (tx + tw - sw - client[0], ty + th + 5 - client[1])
            # Keep the open panel fixed relative to the game client. Resizing
            # the map under a held slider must not move the slider's origin.
            sx = max(client[0], min(client[0] + self.settings_anchor[0], client[0] + client[2] - sw))
            sy = max(client[1], min(client[1] + self.settings_anchor[1], client[1] + client[3] - sh))
            self.settings_anchor = (sx - client[0], sy - client[1])
            self.settings_rect = (sx, sy, sw, sh)
            self._show("settings", self.settings_rect)
        else:
            self.settings_anchor = None
            settings = self.windows["settings"]
            if settings and gui.IsWindow(settings):
                gui.ShowWindow(settings, c.SW_HIDE)
            self.last_rect.pop("settings", None)

    @staticmethod
    def _contains(rect, screen):
        return bool(rect and rect[0] <= screen[0] < rect[0] + rect[2]
                    and rect[1] <= screen[1] < rect[1] + rect[3])

    def _pointer_rect(self, kind):
        if kind == "recenter":
            return self.edge_rect
        if kind == "body":
            return self.body_rect
        if kind == "settings" and (self.state.locked or not self.state.settings_open):
            return None
        return self.last_rect.get(kind)

    def _pointer_hit(self, screen):
        for kind in ("settings", "toolbar", "recenter", "body"):
            if self._contains(self._pointer_rect(kind), screen):
                return kind
        return None

    def _begin_pointer(self, kind, screen, hwnd, *, mouse_button=1):
        """Start only after a mouse-down message delivered to our own window."""
        if not self.sync_input_gate():
            return
        if self.pointer_target is not None:
            return
        hit = self._pointer_hit(screen)
        if mouse_button == 2 and (kind != "body" or hit not in ("body", "recenter")
                                  or not self._contains(self.iso_rect, screen) or self.state.locked):
            return
        if mouse_button == 1 and kind == "body" and hit == "recenter":
            kind = "recenter"
        rect = self._pointer_rect(kind)
        if not self._contains(rect, screen):
            return
        if kind == "body" and hit != "body" and not (mouse_button == 2 and hit == "recenter"):
            return
        x, y = screen[0] - rect[0], screen[1] - rect[1]
        if kind == "toolbar":
            button = toolbar_button(x, rect[3])
            if (button != 0 and self.state.locked) or (button == 2 and not self.can_toggle_plan):
                return
            if button >= 2 and not self.available_views & (1 << (button-2)):
                return
            self.pressed_button = button
        elif self.state.locked:
            return
        elif kind == "recenter":
            self.pressed_button = 3
            self.pressed_rect = rect
        elif kind == "settings":
            if y < 31 and x > rect[2] - 35:
                self.pressed_button = 2
            else:
                self.slider = next((name for name, _, _, _, _, sy in self._sliders()
                                    if abs(y - sy) <= 13), None)
                if self.slider is None:
                    return
        elif kind == "body":
            if mouse_button == 2:
                self.iso_pan = (screen, self.state.iso_offset, self.iso_rect[2:])
            elif self._contains(self.iso_rect, screen):
                self.iso_drag = (screen, self.state.iso_orientation)
            else:
                self.drag = (screen, (self.body_rect[0] - self.client[0], self.body_rect[1] - self.client[1]))
        else:
            return
        self.pointer_target = kind
        self.pointer_button = mouse_button
        self._arm_movement()
        self._move_pointer(screen)
        if self.pointer_target != kind or not self.input_enabled:
            return  # Visibility can change while the transaction is starting.
        import win32gui as gui
        gui.SetCapture(hwnd)
        self.capture_window = hwnd if gui.GetCapture() == hwnd else None
        if mouse_button == 2:
            self.right_release_pending = hwnd
        else:
            self.right_release_pending = None

    def _end_pointer(self, screen):
        if self.pointer_target is None:
            return
        if not self.sync_input_gate():
            return
        kind, pressed = self.pointer_target, self.pressed_button
        rect = self.pressed_rect if kind == "recenter" else self._pointer_rect(kind)
        self._move_pointer(screen)
        if self.pointer_target != kind or not self.input_enabled:
            return  # A mid-release cursor hide cancelled the pending action.
        self._arm_movement()
        self._cancel_capture(preserve_right_release=self.pointer_button == 2)
        if not self._eligible() or not self._contains(rect, screen):
            return
        x, y = screen[0] - rect[0], screen[1] - rect[1]
        if kind == "toolbar" and pressed == toolbar_button(x, rect[3]):
            if pressed == 0:
                self.state.toggle_lock()
                self._apply_lock()
            elif pressed == 1 and not self.state.locked:
                self.state.settings_open = not self.state.settings_open
            elif pressed in (2, 3, 4) and (pressed != 2 or self.can_toggle_plan):
                self.state.toggle_view(1 << (pressed-2), self.available_views)
        elif kind == "settings" and pressed == 2 and y < 31 and x > rect[2] - 35:
            self.state.settings_open = False
        elif kind == "recenter" and pressed == 3:
            self.state.resume_follow()

    def poll_pointer(self, key_state=None, cursor=None, cursor_visible=None):
        import win32api
        import win32gui as gui
        # Independent of redraws and transactions: hidden game cursors need all
        # HUD windows to pass input through, including toolbar/settings islands.
        if not self.sync_input_gate(cursor_visible):
            return
        # No idle mouse/Alt reads and no physical press can start a transaction.
        # The locked toolbar's active lock press must survive frame boundaries.
        if self.pointer_target is None:
            return
        down = bool((key_state or win32api.GetAsyncKeyState)(self.pointer_button) & 0x8000)
        screen = (cursor or gui.GetCursorPos)()
        if down:
            self._move_pointer(screen)
        else:
            self._end_pointer(screen)

    def poll_drag(self, key_state=None, cursor=None):
        # Kept for callers of the previous controls API.
        self.poll_pointer(key_state, cursor)

    def _move_pointer(self, screen):
        if not self.sync_input_gate():
            return
        if self.iso_pan is not None and self.iso_rect is not None:
            anchor, original, size = self.iso_pan
            dx, dy = screen[0] - anchor[0], screen[1] - anchor[1]
            if abs(dx) + abs(dy) >= 2:
                self.state.freeze_iso(self.iso_position)
                self.state.iso_offset = (original[0] + dx/size[0], original[1] + dy/size[1])
        elif self.iso_drag is not None and self.iso_rect is not None:
            anchor, original = self.iso_drag
            dx, dy = screen[0] - anchor[0], screen[1] - anchor[1]
            if abs(dx) + abs(dy) >= 2:
                self.state.freeze_iso(self.iso_position)
                self.state.iso_orientation = drag_orientation(original, dx, dy, *self.iso_rect[2:])
        elif self.drag is not None:
            anchor, origin = self.drag
            self.state.position = (origin[0] + screen[0] - anchor[0], origin[1] + screen[1] - anchor[1])
            self.state.layout(self.client, self.body_rect[2:])
        elif self.slider is not None and self.settings_rect is not None:
            x = screen[0] - self.settings_rect[0]
            minimum, maximum = (25, 100) if self.slider == "opacity" else (60, 180)
            ratio = max(0, min(1, (x - 17) / max(1, self.settings_rect[2] - 36)))
            value = minimum + ratio * (maximum - minimum)
            (self.state.set_opacity if self.slider == "opacity" else self.state.set_scale)(value)

    def _wheel(self, delta, screen):
        if not self.sync_input_gate() or self.state.locked or not self.body_rect:
            return
        x, y, w, h = self.body_rect
        if x <= screen[0] < x + w and y <= screen[1] < y + h:
            if self._pointer_hit(screen) in ("body", "recenter") and self._contains(self.iso_rect, screen):
                ix, iy, iw, ih = self.iso_rect
                point = ((screen[0]-ix)/iw-.5, (screen[1]-iy)/ih-.54)
                self.state.zoom_iso(delta, self.iso_position, point)
                self._arm_movement()
            else:
                self.state.wheel(delta)

    def body_message(self, hwnd, msg, wparam, lparam):
        import win32con as c
        import win32gui as gui
        if msg == c.WM_NCHITTEST:
            return c.HTCLIENT if self.sync_input_gate() and not self.state.locked else c.HTTRANSPARENT
        if msg == c.WM_MOUSEACTIVATE:
            return c.MA_NOACTIVATE
        if msg in (c.WM_CANCELMODE, c.WM_CAPTURECHANGED):
            self._cancel_capture(release=msg != c.WM_CAPTURECHANGED)
            return 0
        if not self._eligible():
            self._cancel_capture()
            return None
        if self.state.locked:
            return None
        if msg == c.WM_LBUTTONDBLCLK:
            if self.pointer_target is not None and self.pointer_button != 1:
                return None
            screen = gui.ClientToScreen(hwnd, point_from_message(lparam))
            if (self.sync_input_gate() and self._pointer_hit(screen) == "body"
                    and self._contains(self.iso_rect, screen)):
                self._cancel_capture()
                self.state.reset_iso()
            else:
                self._begin_pointer("body", screen, hwnd)
            return 0
        if msg == c.WM_LBUTTONDOWN:
            self._begin_pointer("body", gui.ClientToScreen(hwnd, point_from_message(lparam)), hwnd)
            return 0
        if msg == c.WM_LBUTTONUP:
            if self.pointer_button == 1:
                self._end_pointer(gui.ClientToScreen(hwnd, point_from_message(lparam)))
            return 0
        if msg in (c.WM_RBUTTONDOWN, c.WM_RBUTTONDBLCLK):
            if self.pointer_target is None:
                self.right_release_pending = None
            self._begin_pointer("body", gui.ClientToScreen(hwnd, point_from_message(lparam)), hwnd, mouse_button=2)
            return 0 if self.pointer_button == 2 else None
        if msg == c.WM_RBUTTONUP and (self.pointer_button == 2 or self.right_release_pending == hwnd):
            self.right_release_pending = None
            if self.pointer_button == 2:
                self._end_pointer(gui.ClientToScreen(hwnd, point_from_message(lparam)))
            return 0  # No DefWindowProc-generated context menu for our pan.
        if msg == c.WM_CONTEXTMENU and self.right_release_pending == hwnd and lparam != -1:
            self.right_release_pending = None
            return 0
        if msg == c.WM_MOUSEMOVE and (self.drag is not None or self.iso_drag is not None or self.iso_pan is not None):
            self._move_pointer(gui.ClientToScreen(hwnd, point_from_message(lparam)))
            return 0
        if msg == c.WM_MOUSEWHEEL:
            self._wheel(signed_word(wparam >> 16), point_from_message(lparam))
            return 0
        return None

    def _procedure(self, hwnd, msg, wparam, lparam):
        import win32con as c
        import win32gui as gui
        if msg == c.WM_PAINT:
            _dc, paint = gui.BeginPaint(hwnd)
            gui.EndPaint(hwnd, paint)
            return 0
        if msg == c.WM_ERASEBKGND:
            return 1
        if msg == c.WM_NCHITTEST:
            enabled = self.sync_input_gate()
            settings = hwnd == self.windows["settings"]
            return c.HTCLIENT if enabled and (not settings or
                    (not self.state.locked and self.state.settings_open)) else c.HTTRANSPARENT
        if msg == c.WM_MOUSEACTIVATE:
            return c.MA_NOACTIVATE
        if msg == c.WM_CLOSE:
            self.state.settings_open = False
            return 0
        if msg in (c.WM_CANCELMODE, c.WM_CAPTURECHANGED):
            self._cancel_capture(release=msg != c.WM_CAPTURECHANGED)
            return 0
        if not self._eligible():
            self._cancel_capture()
            return gui.DefWindowProc(hwnd, msg, wparam, lparam)
        kind = next((kind for kind, handle in self.windows.items() if handle == hwnd), None)
        x, y = point_from_message(lparam)
        if msg == c.WM_LBUTTONDOWN:
            self._begin_pointer(kind, gui.ClientToScreen(hwnd, (x, y)), hwnd)
            return 0
        if msg == c.WM_LBUTTONUP:
            if self.pointer_button == 1:
                self._end_pointer(gui.ClientToScreen(hwnd, (x, y)))
            return 0
        if msg == c.WM_MOUSEMOVE and self.slider is not None:
            self._move_pointer(gui.ClientToScreen(hwnd, (x, y)))
            return 0
        if msg == c.WM_MOUSEWHEEL:
            self._wheel(signed_word(wparam >> 16), point_from_message(lparam))
            return 0
        return gui.DefWindowProc(hwnd, msg, wparam, lparam)

    def close(self):
        import win32gui as gui
        self.hide()
        for hwnd in self.windows.values():
            if hwnd and gui.IsWindow(hwnd):
                gui.DestroyWindow(hwnd)
        self.windows = {kind: None for kind in self.windows}
        for surface in self.surfaces.values():
            surface.close()
        gui.UnregisterClass(self.atom, self.app)
