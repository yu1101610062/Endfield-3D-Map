import unittest

from mechanism_source import _build_catalog, classify_template


def entity(template, position=None, entity_type=32):
    return {"entityType": entity_type, "detailId": template,
            "position": position or {"x": 1, "y": 20, "z": 3},
            "rotation": {"x": 0, "y": 90, "z": 0}}


class MechanismCatalogTests(unittest.TestCase):
    def setUp(self):
        self.levels = {"a": {"id": "a", "idNum": 3}, "b": {"id": "b", "idNum": 422}}

    def test_templates_are_generic_and_collectibles_do_not_become_mechanisms(self):
        self.assertEqual(classify_template("int_lifter_brand_new_map")[0], "lift")
        self.assertEqual(classify_template("int_simple_travel_pole")[0], "rope")
        self.assertEqual(classify_template("int_unreleased_mechanism")[0], "device")
        for template in ("int_collection_coin", "int_trchest_common", "int_doodad_ore_cluster_iron",
                         "int_narrative_scene_letter", "int_shards_woodenbox_01_coin", "int_fac_travel_pole_2"):
            self.assertIsNone(classify_template(template), template)

    def test_unusual_authored_traversal_families_are_retained_without_map_rules(self):
        self.assertEqual(classify_template("int_rainbow_mushroom_time_limited"), ("bridge", "彩虹桥机关"))
        self.assertEqual(classify_template("int_painting_scroll_green"), ("puzzle", "画卷造路入口"))
        for template in ("int_move_bamboo_4", "int_water_volume_floater_lotus_03",
                         "int_platform_automove_lotus"):
            self.assertEqual(classify_template(template)[0], "platform")
        self.assertEqual(classify_template("int_rotate_bridge_withlight")[0], "bridge")
        self.assertEqual(classify_template("int_006_anchor_tree_story")[0], "device")
        for template in ("int_system_inn_bar_counter", "int_system_snapshot", "int_system_gender_change",
                         "int_vending_machine_area1_1", "int_option_proxy", "int_event_trigger"):
            self.assertIsNone(classify_template(template), template)

    def test_scene_ids_script_slots_and_static_unknown_state(self):
        registry = {"worldEntityBriefInfos": {"300000001": entity("int_rope_port"),
                                               "42200000001": entity("int_jumpmachine"),
                                               "300000002": entity("enemy", entity_type=16)},
                    "m_scriptEntityIdList": [{"scriptIdGlobal": 42200010000, "slotId": 30001}],
                    "m_scriptEntityBriefInfo": [entity("int_lifter_v2")]}
        catalog = _build_catalog(self.levels, registry, {}, {}, 123)
        self.assertEqual(len(catalog.scenes["a"]), 1)
        self.assertEqual(len(catalog.scenes["b"]), 2)
        scripted = catalog.scenes["b"][1]
        self.assertEqual(scripted.id, "script:42200010000:30001")
        self.assertIsNone(scripted.entity_id)
        for item in (*catalog.scenes["a"], *catalog.scenes["b"]):
            self.assertEqual(item.state, "unknown")
            self.assertEqual(item.targets, ())
            self.assertEqual(item.segments, ())

    def test_only_authored_floor_assignment_and_exit_target_are_exposed(self):
        registry = {"worldEntityBriefInfos": {"300000001": entity("int_rope_port"),
                                               "300000002": entity("int_lifter_v2")}}
        marks = {"300000000": [
            {"basicData": {"tierMap": 0, "tierIndex": 0, "markInstId": "300000001"}},
            {"basicData": {"tierMap": 99, "tierIndex": 2}, "visibilityData": {"entityId": 300000002}},
        ]}
        track = {"10": {"start": "a", "end": "b", "pos": {"x": 8, "y": 9, "z": 10}, "quest": "q1"}}
        rows = _build_catalog(self.levels, registry, marks, track, 123).scenes["a"]
        self.assertIsNone(rows[0].tier_index)
        self.assertEqual(rows[1].tier_index, 2)
        self.assertEqual(rows[2].targets[0].scene_id, "b")
        self.assertEqual(rows[2].targets[0].condition, "q1")
        self.assertIsNone(rows[2].targets[0].position)

    def test_mismatched_script_arrays_and_invalid_positions_are_not_guessed(self):
        registry = {"worldEntityBriefInfos": {"300000001": entity("int_rope_port", {"x": float("nan"), "y": 0, "z": 1})},
                    "m_scriptEntityIdList": [{"scriptIdGlobal": 300000000, "slotId": 1}],
                    "m_scriptEntityBriefInfo": [entity("int_lifter_v2"), entity("int_rope_port")]}
        catalog = _build_catalog(self.levels, registry, {}, {}, 123)
        self.assertEqual(catalog.scenes["a"], ())
        self.assertTrue(catalog.warnings)

    def test_malformed_optional_resources_raise_controlled_value_error(self):
        for registry, marks in (([], {}), ({"worldEntityBriefInfos": {"300000001": None}}, {}),
                                ({"m_scriptEntityIdList": [None]}, {}), ({}, {"300000000": None}),
                                ({}, {"300000000": [None]}),
                                ({}, {"300000000": [{"basicData": None}]})):
            with self.subTest(registry=registry, marks=marks):
                with self.assertRaises(ValueError):
                    _build_catalog(self.levels, registry, marks, {}, 123)


if __name__ == "__main__":
    unittest.main()
