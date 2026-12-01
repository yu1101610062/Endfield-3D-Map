"""Synthetic consumer checks. These do not prove live game/probe compatibility."""
import copy
import json
import mmap
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from memory_source import MAPPING_BYTES, MAPPING_PREFIX, MemorySource, ProcessIdentity


class MemorySourceTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.path = Path(self.temp.name) / "latest.json"
        self.clock = [2000.0]
        self.process = ProcessIdentity("Endfield.exe", 1_900_000, r"F:\Example Game\Endfield.exe")
        self.source = MemorySource(self.path, process_checker=lambda _: self.process,
                                   wall_clock=lambda: self.clock[0], monotonic_clock=lambda: self.clock[0])
        self.sample = {
            "schema": 1, "pid": 1234, "session_id": "test-session", "phase": "TailTick",
            "received_utc_ms": 2_000_000, "valid": True, "reason": "ok", "sequence": 10,
            "generation": 1, "source_frame": 600, "sample_monotonic_s": 10.0, "clock": "double",
            "actor_transform_instance_id": 99, "level_id": "map01_lv003", "level_id_num": 3,
            "unity_scene": {"name": "anything"}, "source": "mainCharacter.position",
            "position": {"x": 141.80801391601562, "y": 72.05400085449219, "z": -564.72998046875},
        }
        self.sample["logic_position"] = dict(self.sample["position"])
        self.sample["root_position"] = dict(self.sample["position"])

    def publish(self, sample=None, *, file_ms=None):
        self.path.write_text(json.dumps(self.sample if sample is None else sample), encoding="utf-8")
        mtime = self.clock[0] * 1000 if file_ms is None else file_ms
        os.utime(self.path, ns=(int(mtime * 1_000_000), int(mtime * 1_000_000)))

    def next_sample(self):
        self.clock[0] += .05
        self.sample["received_utc_ms"] += 50
        self.sample["sample_monotonic_s"] += .05
        self.sample["source_frame"] += 3
        self.sample["sequence"] += 3

    def test_original_precision_and_logical_level(self):
        self.publish()
        result = self.source.latest()
        self.assertTrue(result["valid"])
        self.assertEqual(result["position"], self.sample["position"])
        self.assertEqual(result["scene"], "map01_lv003")
        self.assertTrue(result["process_verified"])
        self.assertEqual(result["process_executable_path"], r"F:\Example Game\Endfield.exe")

    def test_native_unity_frame_sample_keeps_precision_and_freshness(self):
        self.sample["phase"] = "UnityUpdate"
        self.publish()
        result = self.source.latest()
        self.assertTrue(result["valid"])
        self.assertEqual(result["position"], self.sample["position"])
        self.clock[0] += .501
        self.publish()
        self.assertFalse(self.source.latest()["valid"])

    def test_optional_main_hud_flag_is_explicit_and_keeps_legacy_xyz_valid(self):
        cases = [({}, None, "unknown"),
                 ({"main_hud": True, "ui_state": "main-hud"}, True, "main-hud"),
                 ({"main_hud": False, "ui_state": "not-main-hud"}, False, "not-main-hud"),
                 ({"main_hud": False}, False, "not-main-hud"),
                 ({"main_hud": None, "ui_state": "unknown"}, None, "unknown"),
                 ({"main_hud": 0}, None, "unknown"),
                 ({"main_hud": "false"}, None, "unknown"),
                 ({"main_hud": False, "ui_state": "main-hud"}, None, "unknown"),
                 ({"ui_state": "not-main-hud"}, None, "unknown")]
        for fields, flag, state in cases:
            with self.subTest(fields=fields):
                self.next_sample()
                self.publish({**self.sample, **fields})
                result = self.source.latest()
                self.assertTrue(result["valid"], result)
                self.assertEqual(result["position"], self.sample["position"])
                self.assertIs(result["main_hud"], flag)
                self.assertEqual(result["ui_state"], state)

    def test_polling_or_rewriting_does_not_refresh_old_sample(self):
        self.publish()
        self.assertTrue(self.source.latest()["valid"])
        self.clock[0] += .501
        self.publish()  # A newly written file containing the same old observation.
        result = self.source.latest()
        self.assertFalse(result["valid"])
        self.assertIsNone(result["position"])
        self.assertEqual(result["reason"], "stale-sample")

    def test_file_age_is_checked_independently(self):
        self.publish(file_ms=1_999_400)
        self.assertEqual(self.source.latest()["reason"], "stale-sample")

    def test_unknown_surface_layer_and_conflicting_context(self):
        for fields, expected in [
            ({}, None),
            (dict(tier_state="surface", character_tier=0, tier_region_id=0, tier_container_id=0), 0),
            (dict(tier_state="surface", character_tier=0, tier_region_id=14, tier_region_index=0, tier_container_id=3), 0),
            (dict(tier_state="layer", character_tier=17, tier_region_id=17, tier_region_index=1, tier_container_id=3), 17),
            (dict(tier_state="layer", character_tier=17, tier_region_id=17, tier_region_index=1, tier_container_id=0), 17),
            (dict(tier_state="layer", character_tier=31, tier_region_id=31), 31),
            (dict(tier_state="surface", character_tier=0, tier_region_id=0), 0),
            (dict(tier_state="layer", character_tier=17, tier_region_id=19, tier_region_index=1, tier_container_id=3), None),
            (dict(tier_state="surface", character_tier=False, tier_region_id=0, tier_container_id=0), None),
        ]:
            self.next_sample()
            self.publish({**self.sample, **fields})
            read = self.source.latest()
            self.assertTrue(read["valid"], read)
            self.assertEqual(read["character_tier"], expected)
            if expected is None:
                self.assertEqual(read["tier_state"], "unknown")

    def test_missing_window_leaves_no_position(self):
        with patch("memory_source.read_mapping") as mapping:
            result = MemorySource(pid_provider=lambda: None).latest()
        self.assertEqual(result["reason"], "game-window-missing")
        self.assertIsNone(result["position"])
        mapping.assert_not_called()

    @unittest.skipUnless(os.name == "nt", "Windows named mapping")
    def test_shared_mapping_lifecycle(self):
        # The test publishes a pagefile mapping owned by this test process, never the game.
        pid = os.getpid()
        self.sample["pid"] = pid
        source = MemorySource(pid_provider=lambda: pid, process_checker=lambda _: self.process,
                              wall_clock=lambda: self.clock[0], monotonic_clock=lambda: self.clock[0])
        self.assertEqual(source.latest()["reason"], "probe-mapping-missing")
        with mmap.mmap(-1, MAPPING_BYTES, tagname=f"{MAPPING_PREFIX}{pid}") as publisher:
            def publish(seq, record):
                raw = json.dumps(record).encode("utf-8") + b"\n"
                struct.pack_into("<II", publisher, 0, seq - 1, len(raw))
                publisher[8:8 + len(raw)] = raw
                struct.pack_into("<I", publisher, 0, seq)

            self.assertEqual(source.latest()["reason"], "incomplete-mapping")
            publish(2, self.sample)
            sample = source.latest()
            self.assertTrue(sample["valid"], sample)
            self.assertEqual(sample["position"], self.sample["position"])
            self.assertEqual(sample["transport"], "shared_memory")
            self.assertNotIn("file_age_ms", sample)
            self.clock[0] += .501
            self.assertEqual(source.latest()["reason"], "stale-sample")
            self.next_sample()
            self.sample["received_utc_ms"] = round(self.clock[0] * 1000)
            publish(4, dict(self.sample, valid=False, reason="unloaded", position=None))
            self.assertEqual(source.latest()["reason"], "probe:unloaded")
            publish(6, dict(self.sample, pid=pid + 1))
            self.assertEqual(source.latest()["reason"], "mapping-pid-mismatch")
            for seq, length in ((7, 8), (8, 0), (8, MAPPING_BYTES)):
                struct.pack_into("<II", publisher, 0, seq, length)
                self.assertEqual(source.latest()["reason"], "incomplete-mapping")
        # Reader must never hold the mapping open after the publisher has gone.
        self.assertEqual(source.latest()["reason"], "probe-mapping-missing")

    @unittest.skipUnless(os.name == "nt", "Windows named mapping")
    def test_shared_mapping_rejects_concurrent_replacement(self):
        import ctypes
        pid = os.getpid()
        source = MemorySource(pid_provider=lambda: pid, process_checker=lambda _: self.process)
        with mmap.mmap(-1, MAPPING_BYTES, tagname=f"{MAPPING_PREFIX}{pid}") as publisher:
            struct.pack_into("<II", publisher, 0, 2, 2)
            publisher[8:10] = b"{}"
            copy_bytes = ctypes.string_at
            def update_during_read(address, length):
                seq, = struct.unpack_from("<I", publisher)
                struct.pack_into("<I", publisher, 0, seq + 2)
                return copy_bytes(address, length)
            with patch("memory_source.ctypes.string_at", side_effect=update_during_read):
                self.assertEqual(source.latest()["reason"], "incomplete-mapping")

    def test_new_sequence_requires_new_frame_and_source_clock(self):
        self.publish()
        self.assertTrue(self.source.latest()["valid"])
        for unchanged in ("source_frame", "sample_monotonic_s"):
            with self.subTest(unchanged=unchanged):
                bad = copy.deepcopy(self.sample)
                bad["sequence"] += 1
                bad["received_utc_ms"] += 50
                bad["source_frame"] += 1
                bad["sample_monotonic_s"] += .05
                bad[unchanged] = self.sample[unchanged]
                self.clock[0] = 2000.05
                self.publish(bad)
                self.assertEqual(self.source.latest()["reason"], "sample-clock-not-advancing")

    def test_same_sequence_cannot_replace_coordinate_or_timestamp(self):
        self.publish()
        self.assertTrue(self.source.latest()["valid"])
        self.sample["received_utc_ms"] += 10
        self.clock[0] += .01
        self.publish()
        self.assertEqual(self.source.latest()["reason"], "same-sequence-changed")

    def test_invalidation_prevents_resurrection_and_new_generation_recovers(self):
        self.publish()
        self.assertTrue(self.source.latest()["valid"])
        previous = copy.deepcopy(self.sample)
        self.next_sample()
        invalid = {**self.sample, "valid": False, "reason": "identity-changed", "position": None}
        self.publish(invalid)
        self.assertEqual(self.source.latest()["reason"], "probe:identity-changed")
        self.publish(previous)
        self.assertEqual(self.source.latest()["reason"], "sample-precedes-invalidation")
        self.next_sample()
        self.sample.update(generation=2, level_id="map01_lv006", actor_transform_instance_id=100)
        self.publish()
        result = self.source.latest()
        self.assertTrue(result["valid"])
        self.assertEqual(result["scene"], "map01_lv006")

    def test_unverified_process_and_reused_pid_fail_closed(self):
        self.publish()
        with patch.object(self.source, "_process_checker", side_effect=PermissionError()):
            result = self.source.latest()
            self.assertEqual(result["reason"], "process-unverified")
            self.assertFalse(result["process_verified"])
        self.process = ProcessIdentity("python.exe", 1_900_000)
        self.assertEqual(self.source.latest()["reason"], "pid-is-not-game")
        self.process = ProcessIdentity("Endfield.exe", 2_000_001)
        self.assertEqual(self.source.latest()["reason"], "pid-reused")

    def test_wrong_source_phase_nonfinite_or_missing_schema_is_rejected(self):
        for change in ({"phase": "initialization"}, {"source": "navigation_height"}, {"schema": True},
                       {"position": {"x": float("nan"), "y": 0, "z": 0}}):
            with self.subTest(change=change):
                self.publish({**self.sample, **change})
                self.assertFalse(self.source.latest()["valid"])

    def test_unity_scene_name_never_substitutes_for_logical_level(self):
        self.sample.update(level_id=None, unity_scene={"name": "map01_lv003"})
        self.publish()
        result = self.source.latest()
        self.assertTrue(result["valid"])
        self.assertIsNone(result["scene"])

if __name__ == "__main__":
    unittest.main()
