"""Identify the artwork on the visible minimap; coordinates always come from the position source."""
from __future__ import annotations

from dataclasses import dataclass
import math
from queue import Empty, SimpleQueue
from threading import Condition, Thread
import time
import zlib

from PIL import Image, ImageGrab


INDEX_SIZE = 1500
MAX_POSITION_ERROR = 7.0
FRESH_SECONDS = .70


def patch_box(u, v):
    # Allow walking around within the same local section of the atlas before rebuilding.
    x, y = (round(t * INDEX_SIZE / 120) * 120 for t in (u, v))
    return (x - 220, y - 220, x + 220, y + 220)


def window_for_pid(pid):
    import win32gui
    import win32process

    hwnd = win32gui.FindWindow("UnityWndClass", "Endfield")
    if not hwnd or win32gui.IsIconic(hwnd) or win32process.GetWindowThreadProcessId(hwnd)[1] != pid:
        raise ValueError("window-unavailable")
    return hwnd


def capture(pid):
    import cv2
    import numpy as np

    hwnd = window_for_pid(pid)
    captured = time.monotonic()
    image = ImageGrab.grab(window=hwnd)
    width, height = image.size
    right, bottom = round(height * 480 / 1440), round(height * 430 / 1440)
    if width < right or right < 110:
        raise ValueError("window-too-small")
    crop = image.crop((0, 0, right, bottom)).resize((480, 430), Image.Resampling.LANCZOS).convert("RGB")
    # Pillow has no OS presentation timestamp. Identical captures cannot extend the observation.
    digest = zlib.crc32(image.resize((128, 72), Image.Resampling.BILINEAR).tobytes())
    digest = zlib.crc32(crop.tobytes(), digest)
    frame = cv2.cvtColor(np.asarray(crop), cv2.COLOR_RGB2BGR)
    return captured, ("pillow", digest), frame


class WindowCapture:
    """Read a timestamped crop of this game HWND. Hold only the newest crop, never a full screenshot."""
    def __init__(self, pid):
        self.pid = pid
        self.hwnd = None
        self.condition = Condition()
        self.control = self.latest = self.seen = None
        self.stopped = self.fallback = self.closed = False

    def _start(self):
        import cv2
        from windows_capture import WindowsCapture

        self.hwnd = window_for_pid(self.pid)
        feed = WindowsCapture(window_hwnd=self.hwnd, cursor_capture=False, draw_border=False, minimum_update_interval=120)

        @feed.event
        def on_frame_arrived(frame, capture_control):
            if self.stopped:
                return
            height = frame.height
            width, bottom = round(height * 480 / 1440), round(height * 430 / 1440)
            if frame.width < width or width < 110:
                return
            # The public adapter exposes the compositor's SystemRelativeTime in 100-nanosecond units.
            stamp = frame.timespan
            crop = cv2.resize(frame.frame_buffer[:bottom, :width, :3], (480, 430), interpolation=cv2.INTER_AREA)
            with self.condition:
                self.latest = (stamp / 10_000_000, ("wgc", stamp), crop)
                self.condition.notify_all()

        @feed.event
        def on_closed():
            with self.condition:
                self.closed = True
                self.condition.notify_all()

        control = feed.start_free_threaded()
        with self.condition:
            self.control = control
            cancelled = self.stopped
        if cancelled and not control.is_finished():
            control.stop()

    def grab(self, pid):
        if not self.fallback and self.control is None and not self.stopped:
            try:
                self._start()
            except (ImportError, OSError, RuntimeError):
                self.fallback = True
        if self.stopped:
            raise ValueError("capture-stopped")
        if self.fallback:
            return capture(pid)
        if window_for_pid(pid) != self.hwnd:
            raise ValueError("window-replaced")
        with self.condition:
            self.condition.wait_for(lambda: self.closed or self.stopped or
                                    (self.latest and self.latest[1] != self.seen), timeout=.6)
            if self.closed or self.stopped or self.latest is None or self.seen == self.latest[1]:
                raise ValueError("no-new-window-frame")
            captured, self.seen, frame = self.latest
            if not -.05 <= time.monotonic() - captured <= FRESH_SECONDS:
                raise ValueError("stale-window-frame")
            return captured, self.seen, frame

    def close(self):
        with self.condition:
            self.stopped = True
            self.latest = None
            control = self.control
            self.condition.notify_all()
        if control and not control.is_finished():
            # Join capture before interpreter teardown without blocking Windows message processing.
            Thread(target=control.stop, daemon=False, name="CloseMinimapCapture").start()


def supported_match(hit, scene_map, position):
    if not hit.get("valid") or hit.get("layer") not in ("surface", "tier"):
        return False
    winner = hit["inliers"]
    runner = hit["runner_inliers"]
    if (winner < 15 or winner < .60 * hit["ratio_matches"] or hit["median_residual_atlas_px"] > 1.75
            or (runner and (winner - runner < 8 or runner >= .65 * winner))):
        return False
    u, v = scene_map.map_uv(position["x"], position["z"])
    return (math.hypot(u - hit["u"], v - hit["v"]) * INDEX_SIZE <= 12 and
            math.hypot(position["x"] - hit["x"], position["z"] - hit["z"]) <= MAX_POSITION_ERROR)


@dataclass
class Observation:
    tier: int
    captured: float
    hit: dict


class VisualTier:
    """One in-flight frame or local reference-index build. Only confirmed, distinct frames survive."""
    def __init__(self, *, grab=None):
        self.grab = grab
        self.device = None
        self.completed = SimpleQueue()
        self.busy = False
        self.key = self.locator = self.scene_map = self.box = None
        self.digest = self.candidate = self.confirmed = None
        self.next_at = 0
        self.reason = "waiting"

    def reset(self):
        if self.device is not None:
            self.device.close()
            self.device = None
        self.key = self.locator = self.scene_map = self.box = None
        self.digest = self.candidate = self.confirmed = None
        self.next_at = 0
        self.reason = "waiting"

    def _worker(self, key, scene_map, locator, box, position, grab):
        result = None
        try:
            if scene_map is None:
                from map_source import load_scene_plan
                scene_map = load_scene_plan(key[2], key[3])
            u, v = scene_map.map_uv(position["x"], position["z"])
            if not (0 <= u <= 1 and 0 <= v <= 1):
                raise ValueError("outside-artwork")
            target_box = patch_box(u, v)
            if locator is None or target_box != box:
                from minimap_probe import MinimapLocator
                locator = MinimapLocator(key[2], quarry=scene_map, box=target_box)
                box = target_box
                reason = "indexed"
            else:
                captured, digest, frame = grab(key[0])
                hit = locator.locate(frame)
                result = captured, digest, hit
                reason = "frame"
        except Exception as exc:
            reason = "unavailable:" + (str(exc) or type(exc).__name__)[:100]
        self.completed.put((key, scene_map, locator, box, result, reason))

    def _accept(self, result, position, now):
        captured, digest, hit = result
        if now - captured > FRESH_SECONDS or not supported_match(hit, self.scene_map, position):
            self.digest = digest
            self.candidate = self.confirmed = None
            self.reason = "weak-or-ambiguous"
            return
        if self.digest == digest:
            self.reason = "repeated-image"
            return
        self.digest = digest
        tier = 0 if hit["layer"] == "surface" else hit["tier"]
        previous = self.candidate
        self.candidate = Observation(tier, captured, hit)
        if previous and previous.tier == tier and 0 < captured - previous.captured <= 1.5:
            self.confirmed = self.candidate
            self.reason = "matched"
        else:
            self.confirmed = None
            self.reason = "confirming"

    def read(self, game_key, sample):
        key = (*game_key, sample["session_id"], sample["generation"])
        if self.key != key:
            self.reset()
            self.key = key
            if self.grab is None:
                self.device = WindowCapture(key[0])
        pos = sample["position"]
        now = time.monotonic()
        try:
            done, scene_map, locator, box, result, reason = self.completed.get_nowait()
        except Empty:
            pass
        else:
            self.busy = False
            if done == key:
                self.scene_map, self.locator, self.box = scene_map, locator, box
                self.reason = reason
                if result is not None:
                    self._accept(result, pos, now)
                else:
                    self.candidate = self.confirmed = None
                    if reason.startswith("unavailable"):
                        self.next_at = now + 1
        if not self.busy and now >= self.next_at:
            self.busy = True
            self.next_at = now + .16
            Thread(target=self._worker, args=(key, self.scene_map, self.locator, self.box, dict(pos), self.grab or self.device.grab),
                   daemon=True, name="MinimapTier").start()
        good = self.confirmed
        if good and now - good.captured <= FRESH_SECONDS and supported_match(good.hit, self.scene_map, pos):
            return good.tier
        return None
