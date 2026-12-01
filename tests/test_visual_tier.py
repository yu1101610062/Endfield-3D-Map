import unittest
from unittest.mock import Mock, patch

from visual_tier import FRESH_SECONDS, VisualTier, supported_match


def match(**changes):
    return dict({"valid": True, "layer": "surface", "tier": None, "x": 15., "z": 25., "u": .5, "v": .4,
                 "inliers": 36, "runner_inliers": 4, "ratio_matches": 43, "median_residual_atlas_px": .35}, **changes)


class VisualTierTests(unittest.TestCase):
    def setUp(self):
        self.scene = Mock()
        self.scene.map_uv.return_value = (.5, .4)
        self.position = {"x": 15., "y": 76., "z": 25.}
        self.vis = VisualTier(grab=lambda _: None)
        self.vis.scene_map = self.scene

    def test_ambiguous_candidates_poor_terrain_and_wrong_xy_never_win(self):
        for changes in ({"layer": "ambiguous"}, {"inliers": 19, "runner_inliers": 14, "ratio_matches": 24},
                        {"inliers": 14, "runner_inliers": 0, "ratio_matches": 16}, {"x": 32.},
                        {"v": .44}, {"median_residual_atlas_px": 2.5}):
            with self.subTest(changes=changes):
                self.assertFalse(supported_match(match(**changes), self.scene, self.position))
        self.assertTrue(supported_match(match(), self.scene, self.position))

    def test_confirmation_requires_distinct_fresh_frames_and_drops_ambiguity(self):
        t = 10.
        self.vis._accept((t, ("wgc", 1), match()), self.position, t+.01)
        self.vis._accept((t+.2, ("wgc", 1), match()), self.position, t+.21)
        self.assertIsNone(self.vis.confirmed)
        self.vis._accept((t+.3, ("wgc", 2), match()), self.position, t+.31)
        self.assertEqual(self.vis.confirmed.tier, 0)
        self.vis._accept((t+.4, ("wgc", 3), match(layer="ambiguous")), self.position, t+.41)
        self.assertIsNone(self.vis.confirmed)
        self.vis._accept((t+.5, ("wgc", 4), match(layer="tier", tier=17)), self.position, t+.51)
        self.assertIsNone(self.vis.confirmed)
        self.vis._accept((t+.6, ("wgc", 5), match(layer="tier", tier=17)), self.position, t+.61)
        self.assertEqual(self.vis.confirmed.tier, 17)
        self.vis._accept((t+.7, ("wgc", 6), match()), self.position, t+.71+FRESH_SECONDS)
        self.assertIsNone(self.vis.confirmed)

    def test_last_good_does_not_survive_scene_change_or_extend_on_same_image(self):
        key = (5, 100, "fixture", "old")
        sample = {"session_id": "A", "generation": 2, "position": self.position}
        self.vis.key = (*key, "A", 2)
        self.vis.busy = True
        self.vis._accept((10, 1, match()), self.position, 10)
        self.vis._accept((10.1, 2, match()), self.position, 10.1)
        with patch("visual_tier.time.monotonic", return_value=10.15):
            self.assertEqual(self.vis.read(key, sample), 0)
        self.vis._accept((10.5, 2, match()), self.position, 10.5)
        with patch("visual_tier.time.monotonic", return_value=10.81):
            self.assertIsNone(self.vis.read(key, sample))
        with patch("visual_tier.time.monotonic", return_value=10.3):
            self.assertIsNone(self.vis.read((5, 100, "fixture", "new"), sample))
            self.assertIsNone(self.vis.confirmed)
