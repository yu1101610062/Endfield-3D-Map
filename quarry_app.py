"""终末地实时地图。自动跟随角色所在场景与地图图层，在 Windows 通知区域控制浮窗。"""
from __future__ import annotations

import argparse
from collections import OrderedDict
import os
from pathlib import Path
from queue import Empty, SimpleQueue
import re
import sys
import tempfile
from threading import Thread
import time

from memory_source import MAX_AGE_MS, MemorySource, check_game_process, normalise_ui_state


TITLE = "终末地实时地图"
SCENE = "map01_lv003"
AUTO = "auto"
MANAGED_NOTICE = "实时地图由加载它的宿主控制启停。地图预览和快照命令见 --help。"


class ManagedOwner:
    """One activation owns one read-only pipe and one game/probe identity."""
    def __init__(self, pid, session_id, *, stdin_handle=None):
        import win32api
        import win32con
        import win32file

        if not (0 < pid <= 0xffffffff and isinstance(session_id, str)
                and re.fullmatch(rf"{pid}-[1-9][0-9]{{0,18}}", session_id)
                and int(session_id.split("-")[1]) <= 0x7fffffffffffffff):
            raise ValueError("模组会话标识必须与游戏 PID 和探针会话一致")
        self.pid = pid
        self.session_id = session_id
        self.handle = win32api.GetStdHandle(win32api.STD_INPUT_HANDLE) if stdin_handle is None else stdin_handle
        if not self.handle or win32file.GetFileType(self.handle) != win32con.FILE_TYPE_PIPE:
            raise ValueError("受管模式需要桌面宿主传入只读控制管道")
        win32api.SetHandleInformation(self.handle, win32con.HANDLE_FLAG_INHERIT, 0)
        self.identity = None

    def connected(self):
        import pywintypes
        import win32pipe

        try:
            _data, waiting, _left = win32pipe.PeekNamedPipe(self.handle, 0)
        except pywintypes.error:
            return False
        # The writer only keeps the pipe alive. No commands or bytes are accepted.
        return waiting == 0

    def game_alive(self):
        try:
            identity = check_game_process(self.pid)
        except (OSError, ValueError):
            identity = None
        if identity is not None and identity.name.casefold() == "endfield.exe":
            if self.identity is None:
                self.identity = identity
            return identity == self.identity
        # A host can start the hidden HUD before the game is observable.
        return self.identity is None

    def watch(self, stop, hwnd):
        import pywintypes
        import win32con
        import win32event as event
        import win32gui

        check_at = 0
        while event.WaitForSingleObject(stop, 0) == event.WAIT_TIMEOUT:
            now = time.monotonic()
            if not self.connected() or (now >= check_at and not self.game_alive()):
                event.SetEvent(stop)
                try:
                    win32gui.PostMessage(hwnd() if callable(hwnd) else hwnd, win32con.WM_CANCELMODE, 0, 0)
                except pywintypes.error:
                    pass
                break
            if now >= check_at:
                check_at = now + .4
            event.WaitForSingleObject(stop, 40)


def find_game_window(owner_pid=None):
    import pywintypes
    import win32gui
    import win32process

    window = win32gui.FindWindow("UnityWndClass", "Endfield")
    try:
        while window:
            pid = win32process.GetWindowThreadProcessId(window)[1]
            if owner_pid is None or owner_pid == pid:
                return window, pid
            window = win32gui.FindWindowEx(0, window, "UnityWndClass", "Endfield")
    except pywintypes.error:
        pass  # A candidate window disappeared while it was being inspected.
    return 0, None


def load_renderer(game_root, scene_id):
    from dataclasses import replace
    from map_source import load_plan_image, load_scene_map
    from quarry_renderer import SceneRenderer

    scene = load_scene_map(game_root, scene_id)
    plan = load_plan_image(game_root, quarry=scene) if scene.has_plan else None
    # Floor loading needs metadata, not a second retained copy of all detailed
    # navigation triangles through a lambda closure.
    metadata = replace(scene, faces=[], face_areas=[], triangles=[])
    return SceneRenderer(scene, plan_image=plan, tier_loader=lambda tier: load_plan_image(game_root, tier=tier, quarry=metadata))


def load_renderer_stages(game_root, scene_id, cancelled):
    """Publish the authored plan first, then add prepared geometry in the worker."""
    from dataclasses import replace
    from map_source import MapDataUnavailable, load_plan_image, load_scene_map, load_scene_plan
    from quarry_renderer import SceneRenderer

    if cancelled():
        raise InterruptedError("Scene changed during map loading")
    try:
        metadata = load_scene_plan(game_root, scene_id)
    except MapDataUnavailable:
        metadata = None
    if cancelled():
        raise InterruptedError("Scene changed during map loading")
    initial = None
    plan_error = None
    if metadata is not None:
        reader = lambda tier: load_plan_image(game_root, tier=tier, quarry=metadata, cancelled=cancelled)
        try:
            raw = load_plan_image(game_root, quarry=metadata, cancelled=cancelled)
            initial = SceneRenderer(metadata, plan_image=raw, tier_loader=reader,
                                    geometry_pending=True, cancelled=cancelled)
        except InterruptedError:
            raise
        except Exception as exc:
            # The authored artwork can be missing or undecodable independently
            # of usable navigation. Continue with real geometry from this scene.
            plan_error = str(exc) or type(exc).__name__
        finally:
            raw = None  # Retain only the prepared <=2304px surface.
        if initial is not None:
            yield initial, False
    scene = load_scene_map(game_root, scene_id, cancelled=cancelled)
    if cancelled():
        raise InterruptedError("Scene changed during map loading")
    if initial is not None:
        complete = SceneRenderer(scene, plan_image=initial._surface[0], plan_prepared=True,
                                 tier_loader=reader, shared_layers=initial._shared_layers,
                                 cancelled=cancelled)
    else:
        if plan_error and not scene.faces:
            raise MapDataUnavailable(f"{scene_id}: native floor plan unavailable: {plan_error}")
        metadata = replace(scene, faces=[], face_areas=[], triangles=[])
        reader = lambda tier: load_plan_image(game_root, tier=tier, quarry=metadata, cancelled=cancelled)
        complete = SceneRenderer(scene, tier_loader=reader, cancelled=cancelled)
        if plan_error:
            complete.set_geometry_status("plan_unavailable")
    yield complete, True


def sample_status(sample):
    if not sample.get("valid") or not sample.get("process_verified"):
        reason = sample.get("reason")
        if reason == "game-window-missing":
            return "等待游戏启动"
        if reason == "probe-mapping-missing":
            return "等待游戏内的位置探针"
        if reason in ("stale-sample", "sample-stopped"):
            return "位置数据已过期"
        return "等待有效坐标" + (" · " + str(reason) if reason else "")
    if not sample.get("scene"):
        return "等待读取当前关卡"
    return None


def target_key(sample, override):
    exe = sample.get("process_executable_path")
    if not override and not exe:
        raise ValueError("无法确定游戏资源目录")
    root = override if override else Path(exe).parent
    return sample["pid"], sample["process_created_unix_ms"], Path(root), sample["scene"]


def display_key(renderer, sample, compact, width, tier, *, max_height=None):
    position = sample["position"]
    return (id(renderer), sample["session_id"], sample["generation"], sample["scene"],
            sample.get("display_layer_status"), sample.get("display_layer_source"),
            position["x"], position["y"], position["z"], compact, width, tier, max_height,
            getattr(renderer, "revision", 0))


class MapLoader:
    """One cancellable load, progressive display, and two scene-local memory entries."""
    def __init__(self, factory=load_renderer, *, stages=None):
        self.factory = factory
        self.stages = stages if stages is not None else (load_renderer_stages if factory is load_renderer else None)
        self.results = SimpleQueue()
        self.loading = False
        self.key = None
        self.renderer = None
        self.complete = False
        self.cache = OrderedDict()
        self.status = ""
        self.retry_at = 0
        self._warmed_root = None

    def prewarm(self, game_root):
        if self.stages is None or self._warmed_root == Path(game_root):
            return
        self._warmed_root = Path(game_root)
        def warm():
            try:
                from map_source import warm_map_catalog
                warm_map_catalog(game_root)
            except Exception:
                pass  # The foreground scene request supplies its normal error/retry UI.
        Thread(target=warm, daemon=True, name="MapCatalogWarmup").start()

    def reset(self):
        self.key = self.renderer = None
        self.complete = False
        self.retry_at = 0

    def get(self, key):
        if key != self.key:
            self.reset()
            self.key = key
            self.status = f"正在读取地图 · {key[3]}"
            if key in self.cache:
                self.renderer = self.cache[key]
                self.cache.move_to_end(key)
                self.complete = True
        while True:
            try:
                done_key, renderer, error, finished = self.results.get_nowait()
            except Empty:
                break
            if finished:
                self.loading = False
            if finished and renderer is not None and not error:
                self.cache[done_key] = renderer
                self.cache.move_to_end(done_key)
                while len(self.cache) > 2:
                    self.cache.popitem(last=False)
            if done_key == self.key:
                if renderer is not None:
                    self.renderer = renderer
                self.complete = finished and not error and renderer is not None
                if error:
                    if self.renderer is not None:
                        self.renderer.set_geometry_status("unavailable")
                    self.status = ("结构读取失败，底图仍可用 · " if self.renderer is not None else "地图读取失败 · ") + error
                    self.retry_at = time.monotonic() + 10
                elif not finished:
                    self.status = "底图已就绪，正在准备结构"
        if not self.complete and not self.loading and time.monotonic() >= self.retry_at:
            self.loading = True
            self.status = f"正在读取地图 · {key[3]}"
            Thread(target=self._load, args=(key,), daemon=True, name="QuarryMapLoader").start()
        return self.renderer

    def _load(self, key):
        finished = False
        try:
            if self.stages is None:
                result = self.factory(key[2], key[3])
                self.results.put((key, result, None, True))
                finished = True
            else:
                for renderer, complete in self.stages(key[2], key[3], lambda: self.key != key):
                    if self.key != key:
                        break
                    self.results.put((key, renderer, None, complete))
                    finished = complete
        except InterruptedError:
            pass
        except Exception as exc:
            self.results.put((key, None, str(exc) or type(exc).__name__, True))
            finished = True
        finally:
            if not finished:
                self.results.put((key, None, None, True))


def desired_layer(renderer, selection, sample):
    if selection != AUTO:
        return (selection, None) if selection in renderer.layer_choices else (None, "unavailable")
    tier = sample.get("character_tier")
    if tier == 0:
        return None, None
    if tier is None:
        return None, "unknown" if len(renderer.layer_choices) > 1 else None
    return (tier, None) if tier in renderer.layer_choices else (None, "unavailable")


class LayerLoader:
    """One background layer at a time; only the foreground thread switches displayed images."""
    def __init__(self):
        self.results = SimpleQueue()
        self.loading = False
        self.failed = None
        self.retry_at = 0

    def ensure(self, renderer, tier):
        try:
            owner, finished_tier, failed = self.results.get_nowait()
        except Empty:
            pass
        else:
            self.loading = False
            if failed and owner is renderer and finished_tier == tier:
                self.failed = (id(renderer), tier)
                self.retry_at = time.monotonic() + 10
        if tier is None or renderer.layer_ready(tier):
            return None
        if self.failed == (id(renderer), tier) and time.monotonic() < self.retry_at:
            return "unavailable"
        if not self.loading:
            self.loading = True
            Thread(target=self._prepare, args=(renderer, tier), daemon=True, name="MapLayerLoader").start()
        return "loading"

    def _prepare(self, renderer, tier):
        try:
            renderer.prepare_layer(tier)
        except InterruptedError:
            # Returning to a cached scene should retry a cancelled floor at once,
            # without the delay reserved for a genuinely unreadable resource.
            self.results.put((renderer, tier, False))
        except Exception:
            self.results.put((renderer, tier, True))
        else:
            self.results.put((renderer, tier, not renderer.layer_ready(tier)))


class DesktopSession:
    def __init__(self, source, maps, game_root=None, tier=None, visual=None, owner=None):
        self.source = source
        self.maps = maps
        self.game_root = game_root
        self.status = "等待游戏启动"
        self.renderer = None
        self.selection = AUTO if tier is None else (tier or None)
        self.tier = None
        self.layers = LayerLoader()
        self.scene = None
        self.visual = visual
        self.owner = owner
        self.position_sample = None
        self._prewarm_pid = None
        self._prewarm_retry_at = 0
        if self.owner is not None:
            self._prewarm(self.owner.pid)

    def _prewarm(self, pid):
        if pid == self._prewarm_pid or time.monotonic() < self._prewarm_retry_at:
            return
        self._prewarm_retry_at = time.monotonic() + 1
        try:
            identity = check_game_process(pid)
            if identity is None or identity.name.casefold() != "endfield.exe" or not identity.exe_path:
                return
            root = Path(self.game_root) if self.game_root else Path(identity.exe_path).parent
            self.maps.prewarm(root)
            self._prewarm_pid = pid
        except (OSError, ValueError):
            pass  # It can precede process visibility; the next poll will retry.

    def reset_visual(self):
        if self.visual is not None:
            self.visual.reset()

    def select_layer(self, tier):
        if tier == AUTO or (self.renderer is not None and tier in self.renderer.layer_choices):
            self.selection = tier

    def poll(self, window_pid):
        self.position_sample = None
        if not window_pid or (self.owner and window_pid != self.owner.pid):
            self.maps.reset()
            self.renderer = None
            self.reset_visual()
            self.status = "等待游戏启动"
            return None
        self._prewarm(window_pid)
        sample = self.source.latest()
        self.status = sample_status(sample)
        if self.owner and not self.status and (
            sample.get("pid") != self.owner.pid or sample.get("session_id") != self.owner.session_id
        ):
            self.status = "等待当前模组会话"
            self.renderer = None
            self.maps.reset()
        if self.status:
            self.reset_visual()
            if not sample.get("scene") or sample.get("scene") != self.scene:
                self.renderer = None
            return None
        if sample["pid"] != window_pid:
            self.status = "等待连接当前游戏窗口"
            return None
        self.position_sample = sample
        if normalise_ui_state(sample)[0] is False:
            # Keep the loaded map, layer and selection while the game shows a menu.
            # Older runtimes without this optional getter retain unknown UI state.
            self.reset_visual()
            self.status = "当前界面已自动隐藏地图"
            return None
        try:
            key = target_key(sample, self.game_root)
        except ValueError as exc:
            self.status = str(exc)
            return None
        renderer = self.maps.get(key)
        if renderer is None:
            self.reset_visual()
            self.renderer = None
            self.status = self.maps.status
            return None
        if self.renderer is not renderer:
            if self.scene is not None and self.scene != sample["scene"]:
                self.selection = AUTO
            if self.selection != AUTO and self.selection not in renderer.layer_choices:
                self.selection = AUTO
            self.renderer, self.tier, self.scene = renderer, None, sample["scene"]
            renderer.set_layer(None)
        tier, status = desired_layer(renderer, self.selection, sample)
        layer_source = "manual" if self.selection != AUTO else "native"
        if status == "unknown" and self.selection == AUTO:
            if self.visual is None:
                from visual_tier import VisualTier
                self.visual = VisualTier()
            screen_tier = self.visual.read(key, sample)
            if screen_tier is not None and (screen_tier or None) in renderer.layer_choices:
                tier, status, layer_source = screen_tier or None, None, "minimap"
        else:
            self.reset_visual()
        status = status or self.layers.ensure(renderer, tier)
        target = None if status else tier
        if self.tier != target:
            renderer.set_layer(target)
            self.tier = target
        sample = dict(sample, display_layer_status=status, display_layer_source=layer_source if not status else None)
        label = {"unknown": "角色图层未知", "loading": "正在读取图层", "unavailable": "当前图层底图不可用"}.get(status)
        action = {"minimap": "小地图自动识层", "native": "自动跟随", "manual": "手选图层"}[layer_source]
        self.status = f"{renderer.display_name} · " + (label or action)
        return renderer, sample


def installed_game_root(override):
    if override is not None:
        return Path(override)
    from memory_source import check_game_process, game_window_pid
    pid = game_window_pid()
    identity = check_game_process(pid) if pid else None
    if identity and identity.name.casefold() == "endfield.exe" and identity.exe_path:
        return Path(identity.exe_path).parent
    raise ValueError("无法自动定位游戏，请使用 --game-root 指定安装目录")


def output_image(path, game_root, *, preview, tier=None, scene_id=None, source=None, factory=load_renderer, visual=None):
    selection = AUTO if tier is None else (tier or None)
    if preview:
        renderer = factory(installed_game_root(game_root), scene_id or SCENE)
        if tier:
            if tier not in renderer.layer_choices:
                raise ValueError(f"游戏资源不含地图图层 {tier}")
            renderer.prepare_layer(tier)
            renderer.set_layer(tier)
        frame = renderer.render(None, width=960, compact=False)
    else:
        source = source or MemorySource()
        try:
            first = source.latest()
            status = sample_status(first)
            if status:
                raise ValueError(status)
            if scene_id and first["scene"] != scene_id:
                raise ValueError(f"当前关卡是 {first['scene']}")
            key = target_key(first, game_root)
            renderer = factory(key[2], key[3])
            vision_deadline = time.monotonic() + 10
            finish_by = vision_deadline + 10
            while time.monotonic() < finish_by:
                # Read afresh after preparing either a scene or an individual layer.
                sample = source.latest()
                if sample_status(sample) or target_key(sample, game_root) != key:
                    raise ValueError("生成快照时场景已改变或位置已失效")
                wanted, state = desired_layer(renderer, selection, sample)
                layer_source = "manual" if selection != AUTO else "native"
                if state == "unknown" and selection == AUTO:
                    if visual is None:
                        from visual_tier import VisualTier
                        visual = VisualTier()
                    screen_tier = visual.read(key, sample)
                    if screen_tier is not None and (screen_tier or None) in renderer.layer_choices:
                        wanted, state, layer_source = screen_tier or None, None, "minimap"
                    elif time.monotonic() < vision_deadline:
                        time.sleep(.08)
                        continue
                if state == "unavailable" and selection != AUTO:
                    raise ValueError(f"游戏资源不含地图图层 {tier}")
                if wanted is not None and not renderer.layer_ready(wanted):
                    renderer.prepare_layer(wanted)
                    continue
                renderer.set_layer(wanted)
                frame = renderer.render(dict(sample, display_layer_status=state,
                                             display_layer_source=layer_source if not state else None), width=960, compact=False)
                if time.time() * 1000 - sample["received_utc_ms"] <= MAX_AGE_MS:
                    break
            else:
                raise ValueError("生成快照时位置或图层持续变化")
        finally:
            if visual is not None:
                visual.reset()
            source.close()
    # Only explicitly requested images are persisted. Keep any previous export if PNG encoding fails.
    path = Path(path)
    tmp_path = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, suffix=".png", delete=False) as tmp:
            tmp_path = Path(tmp.name)
            frame.save(tmp, format="PNG")
        os.replace(tmp_path, path)
    finally:
        if tmp_path is not None:
            tmp_path.unlink(missing_ok=True)


def run_desktop(owner, game_root=None, tier=None):
    import ctypes
    import win32event as event

    if not owner.connected():
        return
    stop = event.CreateEvent(None, True, False, None)
    source = MemorySource(pid_provider=lambda: owner.pid)
    session = DesktopSession(source, MapLoader(), game_root, tier, owner=owner)
    try:
        ctypes.windll.user32.SetProcessDPIAware()
        _desktop_loop(session, stop)
    finally:
        session.reset_visual()
        source.close()
        stop.Close()


class OpacityControls:
    """Session-only keypad controls; inactive polling never reads keyboard state."""
    def __init__(self):
        self.percent = 85
        self.direction = 0
        self.repeat_at = 0
        self.notice_until = 0

    def poll(self, active, now, key_state=None):
        if not active:
            self.direction, self.repeat_at = 0, 0
            return False
        if key_state is None:
            import win32api
            key_state = win32api.GetAsyncKeyState
        # VK_ADD / VK_SUBTRACT are the physical keypad operators with NumLock on or off.
        direction = int(bool(key_state(0x6b) & 0x8000)) - int(bool(key_state(0x6d) & 0x8000))
        if not direction:
            self.direction, self.repeat_at = 0, 0
            return False
        if direction == self.direction and now < self.repeat_at:
            return False
        self.repeat_at = now + (.4 if direction != self.direction else .1)
        self.direction = direction
        self.percent = max(25, min(100, self.percent + direction * 5))
        self.notice_until = now + 2.5
        return True

    def notice(self, now):
        return self.percent if now < self.notice_until else None


def premultiplied_bgra(image):
    """Win32 AC_SRC_ALPHA consumes top-down 32bpp premultiplied BGRA."""
    return image.convert("RGBA").convert("RGBa").tobytes("raw", "BGRa")


class LayeredSurface:
    """One reusable native DIB owned by this HUD, with no game resource writes."""
    def __init__(self):
        import ctypes
        from ctypes import wintypes
        import win32gui
        self.dc = win32gui.CreateCompatibleDC(0)
        self.bitmap = self.original = self.bits = None
        self.size = None
        self.create_dib = ctypes.WinDLL("gdi32", use_last_error=True).CreateDIBSection
        self.create_dib.argtypes = (wintypes.HDC, ctypes.c_void_p, wintypes.UINT,
                                   ctypes.POINTER(ctypes.c_void_p), wintypes.HANDLE, wintypes.DWORD)
        self.create_dib.restype = wintypes.HBITMAP

    def upload(self, image):
        import ctypes
        import struct
        import win32gui
        if image.size != self.size:
            width, height = image.size
            header = ctypes.create_string_buffer(struct.pack("<IiiHHIIiiII", 40, width, -height,
                                                            1, 32, 0, width * height * 4, 0, 0, 0, 0))
            bits = ctypes.c_void_p()
            bitmap = self.create_dib(self.dc, header, 0, ctypes.byref(bits), None, 0)
            if not bitmap:
                raise ctypes.WinError(ctypes.get_last_error())
            previous = win32gui.SelectObject(self.dc, bitmap)
            if self.bitmap is not None:
                win32gui.DeleteObject(self.bitmap)
            else:
                self.original = previous
            self.bitmap, self.bits, self.size = bitmap, bits.value, image.size
        pixels = premultiplied_bgra(image)
        ctypes.memmove(self.bits, pixels, len(pixels))

    def present(self, hwnd, position, percent):
        import win32con as c
        import win32gui
        win32gui.UpdateLayeredWindow(hwnd, None, position, self.size, self.dc, (0, 0), 0,
                                    (c.AC_SRC_OVER, 0, round(255 * percent / 100), c.AC_SRC_ALPHA), c.ULW_ALPHA)

    def close(self):
        import win32gui
        if self.bitmap is not None:
            win32gui.SelectObject(self.dc, self.original)
            win32gui.DeleteObject(self.bitmap)
            self.bitmap = None
        if self.dc:
            win32gui.DeleteDC(self.dc)
            self.dc = None


def opacity_notice(image, percent):
    from PIL import ImageDraw
    from quarry_renderer import font
    image = image.convert("RGBA").copy()
    draw = ImageDraw.Draw(image)
    width, height = image.size
    size = max(10, min(14, round(width * .016)))
    face = font(size, "bold")
    message = f"不透明度 {percent}%  ·  小键盘 + / −"
    box = draw.textbbox((0, 0), message, font=face)
    text_width, text_height = box[2] - box[0], box[3] - box[1]
    from overlay_controls import toolbar_size
    right = width - toolbar_size(width)[0] - 18 if height > 300 else width - 6
    x, y = max(5, right - text_width - 7), 12 if height > 300 else max(4, height - text_height - 12)
    draw.rectangle((x - 7, y - 4, right, y + text_height + 6), fill=(9, 15, 19, 225), outline=(213, 213, 113, 245))
    draw.text((x, y - box[1]), message, font=face, fill=(245, 245, 228, 255))
    return image


def position_overlay(hwnd, game, owner_pid, rect, last_rect):
    """Keep our top-level popup above the verified game without activating either window."""
    import win32con as c
    import win32gui as gui
    import win32process

    # A game may replace its window while the HUD process and map session stay alive.
    if not game or win32process.GetWindowThreadProcessId(game)[1] != owner_pid:
        raise ValueError("地图浮窗只能跟随本次会话的游戏窗口")
    rebound = gui.GetWindow(hwnd, c.GW_OWNER) != game
    if rebound:
        # PyWin32's SetWindowLong wraps SetWindowLongPtr. This changes only our
        # popup's owner; SetParent/WS_CHILD would change its coordinate/input model.
        gui.SetWindowLong(hwnd, c.GWL_HWNDPARENT, game)
        if gui.GetWindow(hwnd, c.GW_OWNER) != game:
            raise ValueError("无法关联本次会话的游戏窗口")
    changed = (rebound or rect != last_rect or not gui.IsWindowVisible(hwnd)
               or not gui.GetWindowLong(hwnd, c.GWL_EXSTYLE) & c.WS_EX_TOPMOST)
    if changed:
        gui.SetWindowPos(hwnd, c.HWND_TOPMOST, *rect,
                         c.SWP_NOACTIVATE | c.SWP_NOOWNERZORDER | c.SWP_SHOWWINDOW)
    return changed


class AsyncFrameRenderer:
    """One drawing worker and one replaceable pending request; never a FIFO backlog."""
    def __init__(self):
        from threading import Condition
        self.condition = Condition()
        self.pending = self.completed = self.last_requested = None
        self.epoch = 0
        self.closed = False
        self.worker = Thread(target=self._run, daemon=True, name="MapFrameRenderer")
        self.worker.start()

    def request(self, key, context, renderer, sample, width, compact, viewport, editable=False):
        with self.condition:
            if self.closed or key == self.last_requested:
                return
            self.last_requested = key
            capture = getattr(renderer, "capture_layer", None)
            layer_snapshot = capture() if callable(capture) else None
            frozen_sample = dict(sample, position=dict(sample["position"]))
            self.pending = (self.epoch, key, context, renderer, frozen_sample, width, compact, viewport, layer_snapshot, editable)
            self.condition.notify()

    def take(self):
        with self.condition:
            completed, self.completed = self.completed, None
            return completed

    def invalidate(self):
        with self.condition:
            self.epoch += 1
            self.pending = self.completed = self.last_requested = None

    def _run(self):
        while True:
            with self.condition:
                self.condition.wait_for(lambda: self.closed or self.pending is not None)
                if self.closed:
                    return
                request, self.pending = self.pending, None
            epoch, key, context, renderer, sample, width, compact, viewport, layer_snapshot, editable = request
            try:
                options = dict(width=width, compact=compact, viewport=viewport, editable=editable, edge_indicator=False)
                if layer_snapshot is not None:
                    options["layer_snapshot"] = layer_snapshot
                raster = renderer.render(sample, **options)
                result = (key, context, sample, raster, None)
            except Exception as exc:
                result = (key, context, sample, None, exc)
            with self.condition:
                if not self.closed and epoch == self.epoch:
                    self.completed = result
                    if result[-1] is not None:
                        self.last_requested = None

    def close(self):
        with self.condition:
            self.closed = True
            self.pending = self.completed = None
            self.condition.notify()
        # Drawing owns no native HWND/GDI handles and cannot hold process exit.
        self.worker.join(timeout=.2)


class FramePresenter:
    """Pixel uploads are independent from popup position and global opacity."""
    def __init__(self, surface):
        self.surface = surface
        self.uploaded = self.presented = None
        self.raster = None

    def reset(self):
        self.uploaded = self.presented = self.raster = None

    def show(self, hwnd, raster, rect, opacity, notice, preview=None, edge=None, edge_drawer=None, editable=False):
        edge_key = None if edge is None else (edge["hit_rect"], edge["triangle"], edge["label"], edge["label_xy"], editable)
        image_key = (id(raster), rect[2:], notice, preview, edge_key)
        uploaded = image_key != self.uploaded
        if uploaded:
            image = raster
            if image.size != rect[2:]:
                from PIL import Image
                # Immediate feedback while the worker prepares native-size detail.
                image = image.resize(rect[2:], Image.Resampling.NEAREST)
            if preview is not None:
                from PIL import Image
                source_box, target_box, transform = preview
                patch = raster.crop(source_box).transform(
                    (target_box[2] - target_box[0], target_box[3] - target_box[1]),
                    Image.Transform.AFFINE, transform, Image.Resampling.NEAREST,
                    fillcolor=(19, 28, 32, 62))
                if image is raster:
                    image = raster.copy()
                image.paste(patch, target_box[:2])
            if edge is not None:
                if image is raster:
                    image = raster.copy()
                edge_drawer(image, edge, editable=editable)
            self.surface.upload(opacity_notice(image, notice) if notice is not None else image)
            self.uploaded, self.raster = image_key, raster
        presentation = (hwnd, rect[:2], opacity)
        if uploaded or self.presented != presentation:
            self.surface.present(hwnd, rect[:2], opacity)
            self.presented = presentation


def iso_preview(renderer, raster, old_sample, old_viewport, width, sample, viewport, compact):
    """Exact reprojection of the available ISO pixels while new vector detail draws."""
    from map_orbit import orientation_key, effective_view_mask
    if (compact or not renderer.has_geometry or min(width, raster.width) < 280
            or old_viewport[:2] != viewport[:2]
            or orientation_key(old_viewport) != orientation_key(viewport)
            or effective_view_mask(old_viewport) != effective_view_mask(viewport)
            or not effective_view_mask(viewport) & 2
            or (width == raster.width and viewport == old_viewport)):
        return None
    import numpy as np
    old_layout = renderer.native_layout(raster.width, view_mask=effective_view_mask(old_viewport))
    layout = renderer.native_layout(width, view_mask=effective_view_mask(viewport))
    old_xyz = np.array([old_sample["position"][axis] for axis in "xyz"])
    xyz = np.array([sample["position"][axis] for axis in "xyz"])
    (old_scale, old_offset), _ = renderer.native_transforms(old_layout, old_xyz, old_viewport)
    (scale, offset), _ = renderer.native_transforms(layout, xyz, viewport)
    a = float(old_scale / scale)
    sx, sy, sr, sb = old_layout["iso"]
    x, y, right, bottom = layout["iso"]
    shift = old_offset - a * offset
    transform = (a, 0., float(a*x + shift[0] - sx), 0., a, float(a*y + shift[1] - sy))
    return (sx, sy, sr, sb), (x, y, right, bottom), transform


def usable_frame(finished, context, sample, now_ms=None):
    """Different drawing sizes/views can preview; other scenes/layers never can."""
    _key, produced_context, produced_sample, _image, error = finished
    now_ms = time.time() * 1000 if now_ms is None else now_ms
    return (error is None and produced_context[0] == context[0] and
            (produced_sample["position"] == sample["position"]
             or now_ms - produced_sample["received_utc_ms"] <= MAX_AGE_MS))


def displayed_iso_rect(renderer, raster, size, compact, preview, viewport=None):
    """Hit testing follows the pixels currently on screen, including resize previews."""
    if compact or not renderer.has_geometry:
        return None
    if preview is not None:
        x, y, right, bottom = preview[1]
        return x, y, right-x, bottom-y
    from map_orbit import effective_view_mask
    source = renderer.iso_content_rect(raster.width, compact, view_mask=effective_view_mask(viewport))
    if source is None:
        return None
    x, y, w, h = source
    sx, sy = size[0] / raster.width, size[1] / raster.height
    left, top = round(x*sx), round(y*sy)
    return left, top, round((x+w)*sx)-left, round((y+h)*sy)-top


def displayed_edge_indicator(renderer, raster, raster_sample, raster_view, size, sample, view, compact, preview):
    if compact or not renderer.has_geometry:
        return None
    if preview is not None:
        return renderer.edge_indicator(size[0], sample, view, display_size=size, view_sample=sample)
    return renderer.edge_indicator(raster.width, sample, raster_view, display_size=size, view_sample=raster_sample)


def _desktop_loop(session, stop):
    import pywintypes
    import win32api
    import win32con as c
    import win32event as event
    import win32gui as gui
    from overlay_controls import OverlayControls

    tray_message = c.WM_APP + 9
    taskbar_created = gui.RegisterWindowMessage("TaskbarCreated")
    app = win32api.GetModuleHandle(None)
    icon = gui.LoadIcon(0, c.IDI_APPLICATION)
    extracted = []
    if getattr(sys, "frozen", False):
        try:
            large, small = gui.ExtractIconEx(sys.executable, 0, 1)
            extracted = large + small
            if extracted:
                icon = (small or large)[0]
        except pywintypes.error:
            pass
    compact = False
    last_rect = last_frame = raster = raster_context = None
    raster_received = 0
    raster_sample = None
    opacity = OpacityControls()
    surface = LayeredSurface()
    presenter = FramePresenter(surface)
    drawing = AsyncFrameRenderer()
    def latest_player_sample():
        sample = session.source.latest()
        if (isinstance(sample, dict) and sample.get("valid") is True
                and sample.get("pid") == session.owner.pid
                and (sample.get("session_id"), sample.get("scene")) == controls.iso_scene
                and normalise_ui_state(sample)[0] is not False):
            return sample
        return None

    controls = OverlayControls(opacity, LayeredSurface, position_overlay, session.owner.pid,
                               latest_sample=latest_player_sample)
    tooltip = ""
    notify_at = 0

    def add_icon(hwnd):
        info = (hwnd, 1, gui.NIF_ICON | gui.NIF_MESSAGE | gui.NIF_TIP, tray_message, icon, TITLE)
        gui.Shell_NotifyIcon(gui.NIM_ADD, info)

    def hide(hwnd):
        nonlocal last_rect, last_frame, raster, raster_context
        controls.hide()
        if gui.IsWindow(hwnd) and gui.IsWindowVisible(hwnd):
            gui.ShowWindow(hwnd, c.SW_HIDE)
        last_rect = last_frame = raster = raster_context = None
        presenter.reset()
        drawing.invalidate()
        opacity.poll(False, time.monotonic())

    def procedure(hwnd, msg, wparam, lparam):
        nonlocal compact, tooltip, notify_at
        handled = controls.body_message(hwnd, msg, wparam, lparam)
        if handled is not None:
            return handled
        if msg == c.WM_PAINT:
            _dc, paint = gui.BeginPaint(hwnd)
            gui.EndPaint(hwnd, paint)
            return 0
        if msg == c.WM_ERASEBKGND:
            return 1
        if msg == c.WM_CLOSE:
            # Lifetime belongs to the activation pipe, including when another desktop app broadcasts WM_CLOSE.
            return 0
        if msg == taskbar_created:
            tooltip, notify_at = "", 0
            return 0
        if msg == tray_message and lparam in (c.WM_RBUTTONUP, c.WM_CONTEXTMENU):
            hide(hwnd)
            menu = gui.CreatePopupMenu()
            try:
                gui.AppendMenu(menu, c.MF_GRAYED, 0, session.status)
                gui.AppendMenu(menu, c.MF_GRAYED, 0, f"地图不透明度：{opacity.percent}%（小键盘 + / −）")
                gui.AppendMenu(menu, c.MF_GRAYED, 0, "小键盘 /：显示或隐藏地图")
                gui.AppendMenu(menu, c.MF_SEPARATOR, 0, None)
                gui.AppendMenu(menu, c.MF_CHECKED if compact else 0, 2, "紧凑模式")
                tiers = {}
                if session.renderer is not None:
                    layers = gui.CreatePopupMenu()
                    gui.AppendMenu(menu, c.MF_POPUP, layers, "地图图层")
                    gui.AppendMenu(layers, c.MF_CHECKED if session.selection == AUTO else 0, 4, "自动跟随角色")
                    gui.AppendMenu(layers, c.MF_SEPARATOR, 0, None)
                    for command, (tier, label) in enumerate(session.renderer.layer_choices.items(), 100):
                        tiers[command] = tier
                        caption = str(label) if tier is None else f"{tier} · {label}"
                        gui.AppendMenu(layers, c.MF_CHECKED if tier == session.selection else 0, command, caption)
                else:
                    gui.AppendMenu(menu, c.MF_GRAYED, 0, "地图图层")
                # The user clicked the tray menu. Regular overlay painting never activates a window.
                try:
                    gui.SetForegroundWindow(hwnd)
                except pywintypes.error:
                    pass
                x, y = gui.GetCursorPos()
                choice = gui.TrackPopupMenu(menu, c.TPM_RETURNCMD | c.TPM_RIGHTBUTTON, x, y, 0, hwnd, None)
                if choice == 2:
                    compact = not compact
                elif choice == 4:
                    session.select_layer(AUTO)
                elif choice in tiers:
                    session.select_layer(tiers[choice])
                gui.PostMessage(hwnd, c.WM_NULL, 0, 0)
            finally:
                gui.DestroyMenu(menu)
            return 0
        return gui.DefWindowProc(hwnd, msg, wparam, lparam)

    wc = gui.WNDCLASS()
    class_name = "EndfieldWorldMapManagedV1"
    wc.hInstance, wc.lpfnWndProc, wc.lpszClassName = app, procedure, class_name
    wc.style = c.CS_DBLCLKS
    atom = gui.RegisterClass(wc)
    style = c.WS_EX_NOACTIVATE | c.WS_EX_TOOLWINDOW | c.WS_EX_LAYERED | c.WS_EX_TRANSPARENT
    def create_window():
        window = gui.CreateWindowEx(style, atom, TITLE, c.WS_POPUP, 0, 0, 0, 0, 0, 0, app, None)
        # UpdateLayeredWindow supplies per-pixel alpha; do not mix it with SetLayeredWindowAttributes.
        controls.attach_body(window)
        return window

    hwnd = create_window()
    watcher = None
    try:
        watcher = Thread(target=session.owner.watch, args=(stop, lambda: hwnd), daemon=True, name="MapOwnerLifetime")
        watcher.start()
        delay = 0
        while event.MsgWaitForMultipleObjects((stop,), False, delay, c.QS_ALLINPUT) != event.WAIT_OBJECT_0:
            if gui.PumpWaitingMessages():
                break
            if event.WaitForSingleObject(stop, 0) != event.WAIT_TIMEOUT:
                break
            if not gui.IsWindow(hwnd):
                # Destroying the owner can also destroy its popup. Keep the
                # activation alive so the game's replacement window can rebind.
                try:
                    gui.Shell_NotifyIcon(gui.NIM_DELETE, (hwnd, 1))
                except pywintypes.error:
                    pass
                controls.hide()
                hwnd = create_window()
                last_rect = last_frame = raster = None
                raster_context = None
                presenter.reset()
                drawing.invalidate()
                tooltip, notify_at = "", 0
            game, pid = find_game_window(session.owner.pid)
            result = session.poll(pid)
            tip = f"{TITLE} · {session.status}"
            if tip != tooltip and time.monotonic() >= notify_at:
                try:
                    if not tooltip:
                        add_icon(hwnd)
                    gui.Shell_NotifyIcon(gui.NIM_MODIFY, (hwnd, 1, gui.NIF_TIP, 0, 0, tip[:63]))
                    tooltip = tip
                except pywintypes.error:
                    tooltip, notify_at = "", time.monotonic() + 2
            delay = 16 if result or last_rect else 160
            try:
                movement_sample = result[1] if result else getattr(session, "position_sample", None)
                if isinstance(movement_sample, dict):
                    view_scene_key = (movement_sample["session_id"], movement_sample["scene"])
                    controls.map_context(view_scene_key, movement_sample, displayed=False)
                    controls.observe_player(movement_sample)
                if result:
                    renderer, sample = result
                    scene_key = (sample["session_id"], sample["generation"], sample["scene"])
                    view_scene_key = (sample["session_id"], sample["scene"])
                eligible = bool(result and gui.GetForegroundWindow() == game and not gui.IsIconic(game))
                controls.state.poll_visibility(eligible)
                if not eligible or not controls.state.manual_visible:
                    hide(hwnd)
                    continue
                opacity.poll(True, time.monotonic())
                controls.poll_pointer()
                _, _, width, height = gui.GetClientRect(game)
                left, top = gui.ClientToScreen(game, (0, 0))
                client = (left, top, width, height)
                panel_width = controls.state.panel_width(client, compact)
                if panel_width < 120 or height < 120:
                    hide(hwnd)
                    continue
                from quarry_renderer import render_size
                size = render_size(panel_width, compact)
                if size[1] > height - 8:
                    panel_width = max(1, int(panel_width * (height - 8) / size[1]))
                    size = render_size(panel_width, compact)
                viewport = controls.state.iso_viewport()
                key = (display_key(renderer, sample, compact, panel_width, session.tier, max_height=height), viewport, not controls.state.locked)
                context = ((id(renderer), scene_key, session.tier, compact, getattr(renderer, "revision", 0)), viewport)
                drawing.request(key, context, renderer, sample, panel_width, compact, viewport, not controls.state.locked)
                finished = drawing.take()
                if finished is not None:
                    done_key, done_context, done_sample, image, error = finished
                    received = done_sample["received_utc_ms"]
                    if error is not None and done_context == context:
                        raise ValueError("地图绘制失败") from error
                    if usable_frame(finished, context, sample):
                        last_frame, raster_context, raster_received, raster = done_key, done_context, received, image
                        raster_sample = done_sample
                if raster is None or raster_context[0] != context[0]:
                    controls.hide()
                    if gui.IsWindowVisible(hwnd):
                        gui.ShowWindow(hwnd, c.SW_HIDE)
                    last_rect = None
                    continue
                if raster_sample["position"] != sample["position"] and time.time() * 1000 - raster_received > MAX_AGE_MS:
                    controls.hide()
                    if gui.IsWindowVisible(hwnd):
                        gui.ShowWindow(hwnd, c.SW_HIDE)
                    last_rect = None
                    continue
                if (event.WaitForSingleObject(stop, 0) != event.WAIT_TIMEOUT
                        or time.time() * 1000 - sample["received_utc_ms"] > MAX_AGE_MS or gui.GetForegroundWindow() != game):
                    hide(hwnd)
                    continue
                rect = controls.state.layout(client, size)
                notice = opacity.notice(time.monotonic())
                preview = iso_preview(renderer, raster, raster_sample, raster_context[1],
                                      panel_width, sample, viewport, compact)
                edge = displayed_edge_indicator(renderer, raster, raster_sample, raster_context[1],
                                                size, sample, viewport, compact, preview)
                presenter.show(hwnd, raster, rect, opacity.percent, notice, preview, edge,
                               renderer.draw_edge_indicator, not controls.state.locked)
                restack = position_overlay(hwnd, game, session.owner.pid, rect, last_rect)
                last_rect = rect
                controls.frame(game, client, rect, sample["received_utc_ms"] + MAX_AGE_MS, restack=restack,
                               iso_rect=displayed_iso_rect(renderer, raster, size, compact, preview, raster_context[1]),
                               sample=sample if preview is not None else raster_sample, scene_key=view_scene_key,
                               edge_rect=edge["hit_rect"] if edge is not None else None,
                               available_views=7 if renderer.has_geometry and not compact and panel_width >= 280 else 1)
            except (pywintypes.error, ValueError, OSError):
                # The game can close or replace its window between Win32 queries.
                hide(hwnd)
    finally:
        event.SetEvent(stop)
        if watcher is not None:
            watcher.join()
        drawing.close()
        controls.close()
        try:
            gui.Shell_NotifyIcon(gui.NIM_DELETE, (hwnd, 1))
        except pywintypes.error:
            pass
        if gui.IsWindow(hwnd):
            gui.DestroyWindow(hwnd)
        surface.close()
        gui.UnregisterClass(wc.lpszClassName, app)
        for owned_icon in extracted:
            gui.DestroyIcon(owned_icon)


def connect_cli_streams():
    """Recover redirected stdout/stderr or a parent's console for a Windows GUI executable."""
    if os.name != "nt" or (sys.stdout is not None and sys.stderr is not None):
        return
    import ctypes
    from ctypes import wintypes
    import msvcrt

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetStdHandle.argtypes = [wintypes.DWORD]
    kernel.GetStdHandle.restype = wintypes.HANDLE
    kernel.GetFileType.argtypes = [wintypes.HANDLE]
    kernel.GetFileType.restype = wintypes.DWORD
    kernel.DuplicateHandle.argtypes = [wintypes.HANDLE, wintypes.HANDLE, wintypes.HANDLE,
                                       ctypes.POINTER(wintypes.HANDLE), wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel.DuplicateHandle.restype = wintypes.BOOL
    kernel.AttachConsole.argtypes = [wintypes.DWORD]
    kernel.AttachConsole.restype = wintypes.BOOL
    if not any(kernel.GetFileType(kernel.GetStdHandle(i)) for i in (-11, -12)):
        kernel.AttachConsole(0xffffffff)  # ATTACH_PARENT_PROCESS
    for number, attr in ((-11, "stdout"), (-12, "stderr")):
        original = kernel.GetStdHandle(number)
        if getattr(sys, attr) is not None or not kernel.GetFileType(original):
            continue
        dup = wintypes.HANDLE()
        if kernel.DuplicateHandle(-1, original, -1, ctypes.byref(dup), 0, False, 2):
            fd = msvcrt.open_osfhandle(dup.value, os.O_WRONLY | os.O_BINARY)
            setattr(sys, attr, os.fdopen(fd, "w", encoding="utf-8", errors="replace", buffering=1))


def main(argv=None):
    if argv is None:
        argv = sys.argv[1:]
    owner_options = ("--map-owner", "--map-session", "--zml-owner", "--zml-session")
    managed_cli = any(arg.partition("=")[0] in owner_options for arg in argv)
    if not managed_cli:
        connect_cli_streams()
        for stream in (sys.stdout, sys.stderr):
            if stream is not None and hasattr(stream, "reconfigure") and not stream.isatty():
                stream.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--game-root", type=Path, help="指定游戏安装目录。默认从已核实的游戏进程自动识别。")
    parser.add_argument("--tier", type=int, metavar="ID", help="手选图层（0 为地表），日常使用自动跟随。")
    parser.add_argument("--scene", metavar="ID", help="静态预览的关卡，或实时快照必须匹配的关卡。")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--snapshot", type=Path, metavar="PNG", help="将角色当前关卡的实时位置导出为图片。")
    mode.add_argument("--preview", type=Path, metavar="PNG", help="导出静态地图预览，可用 --scene 指定关卡。")
    mode.add_argument("--list-scenes", action="store_true", help="列出本机客户端的地图关卡 ID 和名称。")
    mode.add_argument("--stop", action="store_true", help=argparse.SUPPRESS)  # Old scripts can exit cleanly.
    mode.add_argument("--map-owner", "--zml-owner", type=int, metavar="PID", help="由地图宿主指定游戏进程。")
    parser.add_argument("--map-session", "--zml-session", metavar="PID-QPC", help="与宿主控制管道对应的探针会话。")
    if sys.stdout is None and ("--help" in argv or "-h" in argv):
        import ctypes
        ctypes.windll.user32.MessageBoxW(None, parser.format_help(), TITLE, 0x40)
        return 0
    args = parser.parse_args(argv)
    if (args.map_owner is None) != (args.map_session is None):
        parser.error("地图宿主的进程和会话标识必须同时提供")
    if args.scene and not (args.preview or args.snapshot):
        parser.error("--scene 仅用于 --preview 或 --snapshot")
    try:
        if args.list_scenes:
            from map_source import list_scene_maps
            for scene, name in sorted(list_scene_maps(installed_game_root(args.game_root)).items()):
                print(f"{scene}\t{name}")
        elif args.preview or args.snapshot:
            output_image(args.preview or args.snapshot, args.game_root, preview=bool(args.preview), tier=args.tier, scene_id=args.scene)
        elif args.map_owner is not None:
            run_desktop(ManagedOwner(args.map_owner, args.map_session), args.game_root, args.tier)
        elif sys.stdout is not None:
            print(MANAGED_NOTICE)
        elif not args.stop:
            import win32ts
            win32ts.WTSSendMessage(win32ts.WTS_CURRENT_SERVER_HANDLE, win32ts.WTS_CURRENT_SESSION,
                                   TITLE, MANAGED_NOTICE, 0x40, 5, False)
    except Exception as exc:
        detail = str(exc) or type(exc).__name__
        if sys.stderr is not None:
            print(f"{TITLE} · {detail}", file=sys.stderr)
        elif not (args.snapshot or args.preview or args.stop or managed_cli):
            import ctypes
            ctypes.windll.user32.MessageBoxW(None, detail, TITLE, 0x10)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
