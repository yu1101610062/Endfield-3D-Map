"""Locate the quarry HUD against reference tiles read from the installed client."""
from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import threading
import time

import cv2
import numpy as np

from map_source import load_plan_image, load_quarry_map


ROI_W, ROI_H = 480, 430  # Upper left of a window scaled proportionally to 1440 px high.
INDEX_WIDTH = 1500


def find_window():
    user = ctypes.windll.user32
    windows = []
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    @callback_type
    def visit(hwnd, _):
        title = ctypes.create_unicode_buffer(256)
        user.GetWindowTextW(wintypes.HWND(hwnd), title, len(title))
        if title.value == "Endfield" and user.IsWindowVisible(wintypes.HWND(hwnd)):
            windows.append(hwnd)
        return True

    user.EnumWindows(visit, 0)
    if len(windows) != 1:
        raise RuntimeError(f"Expected one visible Endfield window, found {len(windows)}")
    return windows[0]


class WindowFrames:
    """One WGC stream. A slow consumer never queues old frames."""

    def __init__(self, hwnd=None, fps=15):
        self.hwnd = hwnd or find_window()
        if not 1 <= fps <= 60:
            raise ValueError("fps must be in the range 1..60")
        self.fps = fps
        self._condition = threading.Condition()
        self._frame = None
        self._error = None

    def __enter__(self):
        if ctypes.windll.user32.IsIconic(wintypes.HWND(self.hwnd)):
            raise RuntimeError("The game window is minimized.")
        pipeline = (f"gfxcapture=hwnd={self.hwnd}:capture_cursor=0:capture_border=0:"
                    f"display_border=0:max_framerate={self.fps},hwdownload,format=bgra,"
                    f"crop=trunc(ih*{ROI_W}/1440):trunc(ih*{ROI_H}/1440):0:0,"
                    f"scale={ROI_W}:{ROI_H},format=bgr24")
        ffmpeg = shutil.which("ffmpeg.exe")
        if not ffmpeg:
            local = Path(os.environ["LOCALAPPDATA"]) / "Programs/ffmpeg/bin/ffmpeg.exe"
            if not local.is_file():
                raise FileNotFoundError("FFmpeg with the gfxcapture filter is required.")
            ffmpeg = str(local)
        self._proc = subprocess.Popen(
            [ffmpeg, "-nostdin", "-hide_banner", "-loglevel", "error", "-filter_complex",
             pipeline, "-fps_mode", "passthrough", "-f", "rawvideo", "pipe:1"],
            stdout=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW,
        )
        self._thread = threading.Thread(target=self._read, daemon=True)
        self._thread.start()
        return self

    def _read(self):
        count = 0
        size = ROI_W * ROI_H * 3
        try:
            while True:
                data = self._proc.stdout.read(size)
                if len(data) != size:
                    break
                count += 1
                frame = np.frombuffer(data, np.uint8).reshape(ROI_H, ROI_W, 3)
                with self._condition:
                    self._frame = (count, time.monotonic(), frame)
                    self._condition.notify_all()
        finally:
            with self._condition:
                self._error = "The window capture stream ended."
                self._condition.notify_all()

    def latest(self, after=0, timeout=2.0):
        with self._condition:
            ready = self._condition.wait_for(
                lambda: self._error or (self._frame and self._frame[0] > after), timeout)
            window = wintypes.HWND(self.hwnd)
            if not ctypes.windll.user32.IsWindow(window) or ctypes.windll.user32.IsIconic(window):
                raise RuntimeError("The game window is closed or minimized.")
            if self._error:
                raise RuntimeError(self._error)
            if not ready:
                raise TimeoutError("No new game frame.")
            return self._frame

    def __exit__(self, *_):
        self._proc.terminate()
        self._proc.wait()
        self._thread.join(timeout=2)
        self._proc.stdout.close()


def no_position(reason):
    return {"valid": False, "x": None, "y": None, "z": None, "tier": None,
            "layer": None, "inliers": 0, "reason": reason}


def fit_rim(gray, rough):
    """Refine the fixed HUD rim independently of landmarks inside the rotating map."""
    x, y, radius = map(float, rough)
    angles = np.arange(360) * (2*np.pi/360)
    dx, dy = np.cos(angles), np.sin(angles)
    basis = np.column_stack((dx, dy, np.ones(len(dx))))
    image = gray.astype(np.float32)
    for _ in range(2):
        radii = np.arange(radius-9, radius+9, .25)
        xs = (x + radii[:, None]*dx).astype(np.float32)
        ys = (y + radii[:, None]*dy).astype(np.float32)
        strips = cv2.remap(image, xs, ys, cv2.INTER_LINEAR)
        # The rim is a thin bright stroke against both its inner and outer neighbor.
        contrast = strips[10:-10] - .5*(strips[:-20] + strips[20:])
        best_radii = radii[10 + np.argmax(contrast, axis=0)]
        visible = contrast.max(axis=0) > 12
        keep = visible.copy()
        for _ in range(4):
            if keep.sum() < 100:
                return None
            fit = np.linalg.lstsq(basis[keep], best_radii[keep], rcond=None)[0]
            diff = np.abs(best_radii-basis@fit)
            keep = visible & (diff <= max(.75, 2*np.median(diff[keep])))
        # The observations must bracket the center, rather than all being on one arc.
        if keep.sum() < 100 or np.hypot(dx[keep].mean(), dy[keep].mean()) > .45:
            return None
        x, y, radius = x+fit[0], y+fit[1], fit[2]
    return np.array([x, y, radius], dtype=np.float32)


class MinimapLocator:
    def __init__(self, game_root=None, quarry=None, *, box=None):
        quarry = quarry or load_quarry_map(game_root)
        self.scene_map = quarry
        config = quarry.config["basic"]
        self.lo, self.hi = config["worldRectLeftBottom"], config["worldRectRightTop"]
        self.sift = cv2.SIFT_create(contrastThreshold=0.018)
        self.layers = []
        self.circle = None
        self.last_circle_search = 0.0
        for tier in (None, *sorted(map(int, quarry.tier_names))):
            offset = np.zeros(2, dtype=np.float32)
            if box is None:
                image = np.asarray(load_plan_image(game_root, tier, quarry=quarry))
                small = cv2.resize(image, (INDEX_WIDTH, INDEX_WIDTH), interpolation=cv2.INTER_AREA)
            else:
                from map_source import load_plan_patch
                small = np.asarray(load_plan_patch(game_root, quarry, tier, box, atlas_size=INDEX_WIDTH))
                offset[:] = box[:2]
                if not np.any(small[:, :, 3]):
                    continue
            rgb = (small[:, :, :3].astype(np.uint16) * small[:, :, 3:4] // 255).astype(np.uint8)
            points, descriptors = self.sift.detectAndCompute(cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY), None)
            if descriptors is None or len(descriptors) < 2:
                continue
            matcher = cv2.FlannBasedMatcher(dict(algorithm=1, trees=5), dict(checks=80))
            matcher.add([descriptors])
            matcher.train()
            self.layers.append((tier, np.float32([p.pt for p in points]) + offset, matcher))

    def _circle(self, gray):
        if self.circle is None or time.monotonic() - self.last_circle_search >= 1.0:
            self.last_circle_search = time.monotonic()
            smooth = cv2.GaussianBlur(gray, (5, 5), 1.3)
            hits = cv2.HoughCircles(smooth, cv2.HOUGH_GRADIENT, 1.2, 55, param1=90,
                                     param2=42, minRadius=95, maxRadius=135)
            rough = None if hits is None else next(
                (circle for circle in hits[0] if 170 < circle[0] < 256 and 175 < circle[1] < 270), None)
            fitted = None if rough is None else fit_rim(gray, rough)
            if (fitted is None or self.circle is None
                    or np.linalg.norm(self.circle[:2] - fitted[:2]) > 2.0
                    or abs(self.circle[2] - fitted[2]) > 2.0):
                self.circle = fitted
        return self.circle

    def locate(self, frame):
        """Estimate horizontal coordinates. The matched HUD artwork cannot measure player Y."""
        gray = cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY)
        circle = self._circle(gray)
        if circle is None:
            return no_position("minimap_not_found")
        cx, cy, radius = map(float, circle)
        # Drop the center arrow, rotating viewing cone origin, rim and surrounding HUD icons.
        left, top = max(0, int(cx-radius)), max(0, int(cy-radius))
        right, bottom = min(gray.shape[1], math.ceil(cx+radius)), min(gray.shape[0], math.ceil(cy+radius))
        row, col = np.ogrid[top:bottom, left:right]
        d2 = (col-cx)**2 + (row-cy)**2
        mask = ((d2 > (radius*.30)**2) & (d2 < (radius*.90)**2)).astype(np.uint8) * 255
        points, descriptors = self.sift.detectAndCompute(gray[top:bottom, left:right], mask)
        if descriptors is None or len(descriptors) < 10:
            return no_position("insufficient_terrain")
        query_xy = np.float32([p.pt for p in points]) + np.float32([left, top])
        candidates = []
        for tier, reference_xy, matcher in self.layers:
            pairs = matcher.knnMatch(descriptors, k=2)
            hits = [first for first, second in pairs if first.distance < .77 * second.distance]
            # Several SIFT orientations can describe exactly the same physical location.
            distinct = {}
            for h in sorted(hits, key=lambda hit: hit.distance):
                key = tuple(np.rint(query_xy[h.queryIdx]).astype(int))
                distinct.setdefault(key, h)
            hits = list(distinct.values())
            if len(hits) < 10:
                continue
            q = np.float32([query_xy[h.queryIdx] for h in hits])
            r = np.float32([reference_xy[h.trainIdx] for h in hits])
            matrix, selected = cv2.estimateAffinePartial2D(q, r, method=cv2.RANSAC,
                ransacReprojThreshold=3.5, maxIters=2000, confidence=.995)
            if matrix is None:
                continue
            keep = selected.ravel().astype(bool)
            count = int(keep.sum())
            if count < 10 or count < .55*len(hits) or np.min(np.ptp(q[keep], axis=0)) < radius*.40:
                continue
            if cv2.contourArea(cv2.convexHull(q[keep])) < radius**2*.15:
                continue
            center = matrix[:, :2] @ [cx, cy] + matrix[:, 2]
            if not np.all((center >= 0) & (center < INDEX_WIDTH)):
                continue
            residual = np.linalg.norm(q[keep] @ matrix[:, :2].T + matrix[:, 2] - r[keep], axis=1)
            u, v = map(float, center / INDEX_WIDTH)
            x, z = self.scene_map.map_xz(u, v)
            candidates.append({"valid": True, "x": round(float(x), 3), "z": round(float(z), 3),
                "u": u, "v": v,
                "y": None, "tier": tier, "layer": "surface" if tier is None else "tier",
                "inliers": count, "ratio_matches": len(hits),
                "median_residual_atlas_px": round(float(np.median(residual)), 3)})
        if not candidates:
            return no_position("no_consistent_terrain_match")
        candidates.sort(key=lambda c: c["inliers"], reverse=True)
        best = candidates[0]
        best["runner_inliers"] = candidates[1]["inliers"] if len(candidates) > 1 else 0
        for other in candidates[1:]:
            if other["inliers"] < best["inliers"] * .65:
                break
            if math.hypot(other["x"]-best["x"], other["z"]-best["z"]) > 3:
                return no_position("ambiguous_horizontal_position")
            best.update(layer="ambiguous", tier=None)
        return best


class VisualPositionSource:
    def __init__(self, game_root=None, hwnd=None, fps=15, quarry=None):
        self.locator = MinimapLocator(game_root, quarry=quarry)
        self.feed = WindowFrames(hwnd, fps)
        self.last_seq = 0

    def __enter__(self):
        self.feed.__enter__()
        return self

    def __exit__(self, *exc):
        self.feed.__exit__(*exc)

    def sample(self, timeout=1.0):
        try:
            seq, stamp, frame = self.feed.latest(self.last_seq, timeout)
        except (TimeoutError, RuntimeError) as exc:
            return {**no_position(str(exc)), "seq": self.last_seq, "age_ms": None, "processing_ms": None,
                    "captured_monotonic": None, "matched_monotonic": None}
        self.last_seq = seq
        start = time.monotonic()
        result = self.locator.locate(frame)
        end = time.monotonic()
        if end-stamp > .5:
            result = no_position("stale_capture")
        return {**result, "seq": seq, "captured_monotonic": stamp, "matched_monotonic": end,
                "age_ms": round((end-stamp)*1000, 2),
                "processing_ms": round((end-start)*1000, 2)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-root", type=Path)
    parser.add_argument("--hwnd", type=lambda x: int(x, 0))
    parser.add_argument("--fps", type=int, default=15)
    parser.add_argument("--frames", type=int, default=15)
    args = parser.parse_args()
    with VisualPositionSource(args.game_root, args.hwnd, args.fps) as source:
        for _ in range(args.frames):
            print(json.dumps(source.sample(), ensure_ascii=False), flush=True)
