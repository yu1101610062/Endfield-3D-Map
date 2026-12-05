import copy
import unittest
import numpy as np
from collision_policy import exclusion_reason
from restore_static_boxes import restore


class StaticBoxPolicy(unittest.TestCase):
    def shape(self, flags=0x9180A):
        return dict(key=["InitChunkData_0_0_0_0", 1, "box", 0], flags=flags, layerCode=1,
                    pos=[0, 1.5, 0], matrix=[[4, 0, 0], [0, 1.5, 0], [0, 0, .1]])

    def test_known_modifiers_are_not_inactive(self):
        for flags in (0, 2, 8, 2048, 530440, 595978, 131072):
            self.assertIsNone(exclusion_reason(self.shape(flags)))

    def test_build_number_does_not_change_box_filter(self):
        for version in (1, 40000000, 0xffffffff):
            with self.subTest(version=version):
                self.assertIsNone(exclusion_reason(self.shape(), version))
                self.assertEqual(exclusion_reason(self.shape(0x9180A | 16), version), "unknown_options")
                meta = dict(origin=[0, 1, 0], radius=10, halfHeight=5, version=version)
                _, kept, stats = restore(meta, [self.shape(), self.shape(16)])
                self.assertEqual(len(kept), 1)
                self.assertEqual(stats["unknown_options"], 1)

    def test_unknown_dynamic_and_no_collision_remain_excluded(self):
        for flags in (1, 16, 32, 64, 1024, 0x9180A | 16, 1 << 30):
            self.assertIsNotNone(exclusion_reason(self.shape(flags)))
        trigger = self.shape(); trigger["layerCode"] = 3
        self.assertIsNotNone(exclusion_reason(trigger))
        phase = self.shape(); phase["key"][0] = "InitChunkData_0_0_1_0"
        self.assertIsNotNone(exclusion_reason(phase))
        mesh = self.shape(); mesh["key"][2] = "mesh"
        self.assertIsNotNone(exclusion_reason(mesh))

    def test_restore_geometry_scope_and_duplicates(self):
        meta = dict(origin=[0, 1, 0], radius=10, halfHeight=5)
        box = self.shape(); duplicate = copy.deepcopy(box); duplicate["key"][1] = 2
        outside = copy.deepcopy(box); outside["pos"][0] = 30
        geometry, kept, stats = restore(meta, [box, duplicate, outside, self.shape(16)])
        self.assertEqual(len(kept), 1)
        self.assertEqual(geometry[0].shape, (12, 3, 3))
        np.testing.assert_allclose(geometry[0].min((0, 1)), [-4, 0, -.1])
        np.testing.assert_allclose(geometry[0].max((0, 1)), [4, 3, .1])
        self.assertEqual(stats["duplicate_boxes"], 1)
        self.assertEqual(stats["outside_window"], 1)
        bad = self.shape(); bad["matrix"][0][0] = float("nan")
        with self.assertRaises(ValueError): restore(meta, [bad])


if __name__ == "__main__":
    unittest.main()
