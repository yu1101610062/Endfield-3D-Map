"""Consume the read-only in-game position probe; never attach to game memory."""
from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
from dataclasses import dataclass
from functools import lru_cache
import json
import math
import os
from pathlib import Path
import time


MAX_AGE_MS = 500
MAX_FILE_BYTES = 32 * 1024
MAPPING_PREFIX = "Local\\EndfieldQuarryPositionV1-"
MAPPING_BYTES = 65536
MAPPING_HEADER_BYTES = 8
FILE_MAP_READ = 0x0004
SOURCES = {"mainCharacter.position": "logic_position", "mainCharacter.rootCom.transform.position": "root_position"}


@dataclass(frozen=True)
class ProcessIdentity:
    name: str
    created_unix_ms: int
    exe_path: str | None = None


@lru_cache(maxsize=1)
def _kernel_api():
    if os.name != "nt":
        raise OSError("process-verification-unavailable")
    api = ctypes.WinDLL("kernel32", use_last_error=True)
    api.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    api.OpenProcess.restype = wintypes.HANDLE
    api.CloseHandle.argtypes = [wintypes.HANDLE]
    api.CloseHandle.restype = wintypes.BOOL
    api.QueryFullProcessImageNameW.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
    api.QueryFullProcessImageNameW.restype = wintypes.BOOL
    api.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
    api.GetExitCodeProcess.restype = wintypes.BOOL
    api.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
    api.GetProcessTimes.restype = wintypes.BOOL
    api.OpenFileMappingW.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR]
    api.OpenFileMappingW.restype = wintypes.HANDLE
    api.MapViewOfFile.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.DWORD, wintypes.DWORD, ctypes.c_size_t]
    api.MapViewOfFile.restype = wintypes.LPVOID
    api.UnmapViewOfFile.argtypes = [wintypes.LPCVOID]
    api.UnmapViewOfFile.restype = wintypes.BOOL
    return api


def check_game_process(pid: int) -> ProcessIdentity:
    """Query executable identity and lifetime only; permission failure stays unverified."""
    api = _kernel_api()
    handle = api.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION, no VM_READ.
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        code = wintypes.DWORD()
        size = wintypes.DWORD(32768)
        path = ctypes.create_unicode_buffer(size.value)
        created, exited, kernel, user = (wintypes.FILETIME() for _ in range(4))
        if not (api.GetExitCodeProcess(handle, ctypes.byref(code)) and
                api.QueryFullProcessImageNameW(handle, 0, path, ctypes.byref(size)) and
                api.GetProcessTimes(handle, ctypes.byref(created), ctypes.byref(exited), ctypes.byref(kernel), ctypes.byref(user))):
            raise ctypes.WinError(ctypes.get_last_error())
        if code.value != 259:  # STILL_ACTIVE
            raise OSError("process-exited")
        ticks = (created.dwHighDateTime << 32) | created.dwLowDateTime
        return ProcessIdentity(Path(path.value).name, (ticks - 116444736000000000) // 10000, path.value)
    finally:
        api.CloseHandle(handle)


@lru_cache(maxsize=1)
def _window_api():
    api = ctypes.WinDLL("user32", use_last_error=True)
    api.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
    api.FindWindowW.restype = wintypes.HWND
    api.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    api.GetWindowThreadProcessId.restype = wintypes.DWORD
    return api


def game_window_pid():
    if os.name != "nt":
        return None
    api = _window_api()
    window = api.FindWindowW("UnityWndClass", "Endfield")
    pid = wintypes.DWORD()
    if window and api.GetWindowThreadProcessId(window, ctypes.byref(pid)):
        return pid.value or None
    return None


def read_mapping(pid):
    """Copy a coherent publication. Both mapped addresses and handles belong to this reader."""
    api = _kernel_api()
    handle = api.OpenFileMappingW(FILE_MAP_READ, False, f"{MAPPING_PREFIX}{pid}")
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        address = api.MapViewOfFile(handle, FILE_MAP_READ, 0, 0, MAPPING_BYTES)
        if not address:
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            # The x64 writer marks each update odd, then publishes payload and length before the even commit.
            sequence = ctypes.c_uint32.from_address(address)
            for _ in range(3):
                before = sequence.value
                if not before or before & 1:
                    continue
                length = ctypes.c_uint32.from_address(address + 4).value
                if not 0 < length <= MAPPING_BYTES - MAPPING_HEADER_BYTES:
                    continue
                raw = ctypes.string_at(address + MAPPING_HEADER_BYTES, length)
                if sequence.value == before:
                    return raw
            return None
        finally:
            api.UnmapViewOfFile(address)
    finally:
        api.CloseHandle(handle)


def _object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate-json-key")
        result[key] = value
    return result


def _integer(value, minimum=0):
    return type(value) is int and minimum <= value < 2**53


def _number(value):
    if type(value) not in (int, float):
        return False
    try:
        return math.isfinite(value)
    except OverflowError:
        return False


def _vector(value):
    return isinstance(value, dict) and all(_number(value.get(axis)) for axis in "xyz")


def normalise_character_tier(sample):
    """Keep older, incomplete or contradictory tier telemetry usable as XYZ with unknown layer."""
    tier = sample.get("character_tier")
    state = sample.get("tier_state")
    region, index = sample.get("tier_region_id"), sample.get("tier_region_index")
    if not all(_integer(value) for value in (tier, region)):
        return None, "unknown"
    if tier == 0 and state == "surface" and (region == 0 or (_integer(index) and index == 0)):
        return 0, "surface"
    if tier > 0 and state == "layer" and tier == region and (index is None or _integer(index, 1)):
        return tier, "layer"
    return None, "unknown"


def normalise_ui_state(sample):
    """Older probes and incomplete UI metadata remain unknown, never an inferred menu."""
    main_hud = sample.get("main_hud")
    if type(main_hud) is not bool:
        return None, "unknown"
    state = "main-hud" if main_hud else "not-main-hud"
    if sample.get("ui_state") not in (None, state):
        return None, "unknown"
    return main_hud, state


class MemorySource:
    def __init__(self, path: Path | None = None, *, process_checker=check_game_process, pid_provider=game_window_pid,
                 wall_clock=time.time, monotonic_clock=time.monotonic):
        self.path = Path(path) if path is not None else None
        self._pid_provider = pid_provider
        self._process_checker = process_checker
        self._wall_clock = wall_clock
        self._monotonic_clock = monotonic_clock
        self._identity = None
        self._previous = None
        self._previous_seen = None
        self._anchor = None
        self._invalid_at = None

    def unavailable(self, reason, *, process_verified=False):
        source = "memory_probe_file" if self.path is not None else "memory_probe_mapping"
        return {"valid": False, "source": source, "reason": reason,
                "process_verified": process_verified, "position": None}

    def latest(self) -> dict:
        try:
            pid = file_ms = None
            if self.path is None:
                pid = self._pid_provider()
                if not pid:
                    return self.unavailable("game-window-missing")
                raw = read_mapping(pid)
                if raw is None:
                    return self.unavailable("incomplete-mapping")
                raw = raw.decode("utf-8")
            else:
                with self.path.open("rb") as stream:
                    before = os.fstat(stream.fileno())
                    raw = stream.read(MAX_FILE_BYTES + 1)
                    after = os.fstat(stream.fileno())
                if len(raw) > MAX_FILE_BYTES or (before.st_mtime_ns, before.st_size) != (after.st_mtime_ns, after.st_size):
                    return self.unavailable("incomplete-file")
                file_ms = after.st_mtime_ns / 1_000_000
            sample = json.loads(raw, object_pairs_hook=_object,
                                parse_constant=lambda _: (_ for _ in ()).throw(ValueError("nonfinite-json")))
            if pid is not None and (not isinstance(sample, dict) or sample.get("pid") != pid):
                return self.unavailable("mapping-pid-mismatch")
            return self._validate(sample, file_ms)
        except FileNotFoundError:
            return self.unavailable("probe-file-missing" if self.path is not None else "probe-mapping-missing")
        except (OSError, ValueError, UnicodeError, TypeError):
            return self.unavailable("unreadable-probe-file" if self.path is not None else "unreadable-probe-mapping")

    def _validate(self, sample, file_ms):
        fail = self.unavailable
        if not isinstance(sample, dict) or sample.get("schema") != 1 or type(sample.get("schema")) is not int:
            return fail("unsupported-schema")
        if type(sample.get("valid")) is not bool or not _integer(sample.get("pid"), 1) or not _integer(sample.get("received_utc_ms"), 1):
            return fail("invalid-envelope")
        now_ms = self._wall_clock() * 1000
        now_mono = self._monotonic_clock()
        age_ms = now_ms - sample["received_utc_ms"]
        ages = [age_ms] if file_ms is None else [age_ms, now_ms - file_ms]
        if min(ages) < -50:
            return fail("future-timestamp")
        if max(ages) > MAX_AGE_MS:
            return fail("stale-sample")
        try:
            process = self._process_checker(sample["pid"])
        except (OSError, ValueError):
            return fail("process-unverified")
        if process.name.casefold() != "endfield.exe":
            return fail("pid-is-not-game")
        if process.created_unix_ms > sample["received_utc_ms"]:
            return fail("pid-reused")
        if not sample["valid"]:
            # Invalid publications never expose a previous position.
            self._invalid_at = (sample["pid"], sample["received_utc_ms"])
            return fail("probe:" + str(sample.get("reason", "unavailable"))[:80], process_verified=True)
        session = sample.get("session_id")
        if not isinstance(session, str) or not session or len(session) > 128:
            return fail("missing-session-id", process_verified=True)
        if (sample.get("phase") not in {"TailTick", "UnityUpdate"} or sample.get("reason") != "ok" or
                sample.get("source") not in SOURCES or sample.get("clock") not in ("double", "float")):
            return fail("invalid-sample-source", process_verified=True)
        if not all(_integer(sample.get(key), 1 if key == "sequence" else 0) for key in ("sequence", "generation", "source_frame")):
            return fail("invalid-sample-counters", process_verified=True)
        sampled = sample.get("sample_monotonic_s")
        if not _number(sampled) or sampled < 0 or not _vector(sample.get("position")):
            return fail("invalid-position-or-clock", process_verified=True)
        selected = sample.get(SOURCES[sample["source"]])
        if not _vector(selected) or any(selected[axis] != sample["position"][axis] for axis in "xyz"):
            return fail("inconsistent-position-source", process_verified=True)
        level = sample.get("level_id")
        if level is not None and (not isinstance(level, str) or len(level) > 128):
            return fail("invalid-logical-level", process_verified=True)

        identity = (sample["pid"], process.created_unix_ms, session)
        if (self._invalid_at is not None and sample["pid"] == self._invalid_at[0] and
                sample["received_utc_ms"] <= self._invalid_at[1]):
            return fail("sample-precedes-invalidation", process_verified=True)
        if identity != self._identity:
            self._identity, self._previous, self._anchor = identity, None, None
        previous = self._previous
        if previous is not None:
            if sample["sequence"] < previous["sequence"] or sample["generation"] < previous["generation"]:
                return fail("counter-regressed", process_verified=True)
            if sample["sequence"] == previous["sequence"]:
                if sample != previous:
                    return fail("same-sequence-changed", process_verified=True)
                if (now_mono - self._previous_seen) * 1000 > MAX_AGE_MS:
                    return fail("sample-stopped", process_verified=True)
            else:
                if (sample["source_frame"] <= previous["source_frame"] or sampled <= previous["sample_monotonic_s"] or
                        sample["received_utc_ms"] <= previous["received_utc_ms"]):
                    return fail("sample-clock-not-advancing", process_verified=True)
                if sample["generation"] == previous["generation"] and any(
                    sample.get(key) != previous.get(key) for key in ("level_id", "actor_transform_instance_id")
                ):
                    return fail("identity-changed-without-generation", process_verified=True)
        # Unity's clock has a different origin: compare elapsed durations, never absolute clock values.
        if self._anchor is None:
            self._anchor = (sampled, sample["received_utc_ms"])
        source_elapsed = (sampled - self._anchor[0]) * 1000
        publisher_elapsed = sample["received_utc_ms"] - self._anchor[1]
        if abs(source_elapsed - publisher_elapsed) > MAX_AGE_MS:
            return fail("source-clock-diverged", process_verified=True)
        if previous is None or sample["sequence"] != previous["sequence"]:
            self._previous, self._previous_seen = dict(sample), now_mono
        result = dict(sample)
        result["character_tier"], result["tier_state"] = normalise_character_tier(sample)
        result["main_hud"], result["ui_state"] = normalise_ui_state(sample)
        result.update({"scene": level, "age_ms": max(0, age_ms),
                       "transport": "file" if file_ms is not None else "shared_memory",
                       "process_verified": True, "process_created_unix_ms": process.created_unix_ms,
                       "process_executable_path": process.exe_path})
        if file_ms is not None:
            result.update(file_age_ms=max(0, now_ms - file_ms), modified_unix_ms=file_ms)
        return result

    def close(self):
        pass


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--file", "--memory-file", type=Path, help="Read a legacy probe JSON file instead of shared memory.")
    parser.add_argument("--watch", action="store_true", help="Print original-precision JSON on each sample/status change.")
    args = parser.parse_args()
    source = MemorySource(args.file)
    previous = None
    try:
        while True:
            sample = source.latest()
            identity = {key: value for key, value in sample.items() if key not in ("age_ms", "file_age_ms")}
            if identity != previous:
                print(json.dumps(sample, ensure_ascii=False, allow_nan=False), flush=True)
                previous = identity
            if not args.watch:
                return 0 if sample["valid"] else 1
            time.sleep(1 / 60)
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
