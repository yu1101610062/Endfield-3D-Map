import unittest
import math
from types import SimpleNamespace
from unittest.mock import patch

import numpy as np
from PIL import Image, ImageChops, ImageColor, ImageDraw

from quarry_renderer import BG, GOLD, H, PANEL, SECTION, HEADER_TOOLS, COMPACT_HEADER_TOOLS, QuarryRenderer, SceneRenderer, iso_edge_indicator_for_point, iso_content_rect as layout_iso_rect
from mesh_regions import partition_surface
from map_orbit import IDENTITY,drag_orientation,orientation_matrix
from native_map_gpu import camera_depth_axis


class RendererCoordinates(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        floors = [((0, y, -40), (30, y, -40), (30, y, 0), (0, y, 0)) for y in (0, 15)]
        triangles = [(face[0], face[i], face[i + 1]) for face in floors for i in (1, 2)]
        quarry = SimpleNamespace(
            scene_id="map01_lv003",
            display_name="阿伯莉采石场",
            tier_names={18: "档案库"},
            faces=floors,
            triangles=triangles,
            map_uv=lambda x, z: (x / 40, -z / 40),
        )
        cls.r = QuarryRenderer(
            quarry,
            Image.new("RGBA", (120, 120), "navy"),
            tier_images=[(18, Image.new("RGBA", (120, 120), "gray"))],
        )

    def setUp(self):
        self.r.set_layer(None)

    def test_height_changes_two_views_with_same_top_marker(self):
        r = self.r
        frames = []
        for y in (4, 10):
            p = np.array([15.0, y, -20.0])
            sample = {
                "valid": True,
                "scene": "map01_lv003",
                "position": dict(zip("xyz", p)),
            }
            frame = r.render(sample)
            frames.append(frame)
            for xy in (
                p[[0, 2]] * [1, -1] * r.plan_scale + r.plan_center,
                [(r.iso_box[0] + r.iso_box[2]) * .5, r.iso_box[1] + (r.iso_box[3] - r.iso_box[1]) * .54],
                [(r.section_box[0] + r.section_box[2]) * .5, r.section_box[1] + (r.section_box[3] - r.section_box[1]) * .54],
            ):
                self.assertEqual(
                    frame.getpixel(tuple(map(round, xy))), ImageColor.getrgb(GOLD) + (255,)
                )
        for box in (r.iso_box, r.section_box):
            self.assertIsNotNone(ImageChops.difference(frames[0].crop(box), frames[1].crop(box)).getbbox(alpha_only=False))
        segments = r._cut(15)
        self.assertEqual(len(segments), 4)
        np.testing.assert_allclose(segments[:, 1], segments[:, 3])
        self.assertEqual(len(np.unique(segments[:, 1])), 2)

    def test_floor_changes_only_plan_and_never_adds_a_preview_player(self):
        r = self.r
        surface = r.render()
        r.set_layer(18)
        layer = r.render()
        self.assertIsNotNone(ImageChops.difference(surface, layer).getbbox(alpha_only=False))
        self.assertIsNone(
            ImageChops.difference(
                surface.crop((425, 0, 960, H)), layer.crop((425, 0, 960, H))
            ).getbbox(alpha_only=False)
        )
        stale = {
            "valid": False,
            "scene": "map01_lv003",
            "position": {"x": 15, "y": 7, "z": -20},
        }
        elsewhere = {**stale, "valid": True, "scene": "another_scene"}
        for sample in (stale, elsewhere):
            self.assertIsNone(ImageChops.difference(r.render(sample), layer).getbbox())

    def test_plan_only_scene_uses_full_affine_for_swapped_axes_and_scene_identity(self):
        atlas = Image.new("RGBA", (200, 200), "midnightblue")
        atlas.paste("red", (146, 46, 154, 54))
        scene = SimpleNamespace(
            scene_id="other",
            display_name="基地",
            tier_names={},
            faces=[],
            triangles=[],
            map_uv=lambda x, z: (z / 100, x / 100),
        )
        r = SceneRenderer(scene, atlas)
        sample = {
            "valid": True,
            "scene": "other",
            "position": {"x": 25, "y": 80, "z": 75},
        }
        # In this atlas up is -X and right is +Z.
        xy = tuple(map(round, r.plan_scale * np.array([75, 25]) + r.plan_center))
        base = r.render().getpixel(xy)
        self.assertGreater(base[0], 220)
        self.assertEqual(r.render(sample).getpixel(xy), ImageColor.getrgb(GOLD) + (255,))
        self.assertIsNone(
            ImageChops.difference(
                r.render(), r.render({**sample, "scene": "previous"})
            ).getbbox()
        )
        self.assertEqual(r.render(sample, compact=True).mode, "RGBA")

    def test_geometry_only_never_requests_ui_coordinates_or_floor_textures(self):
        scene = SimpleNamespace(
            scene_id="solo",
            display_name="副本",
            tier_names={},
            faces=self.r.faces,
            triangles=self.r.tri,
            map_uv=lambda *args: self.fail("geometry used UI transform"),
        )
        r = SceneRenderer(scene)
        sample = {
            "valid": True,
            "scene": "solo",
            "position": {"x": 15, "y": 4, "z": -20},
        }
        self.assertEqual(
            r.render(sample, compact=True, width=480).getpixel((128, 109)),
            ImageColor.getrgb(GOLD) + (255,),
        )
        self.assertGreater(np.std(np.asarray(r.render())), 10)

    def test_regions_color_touching_areas_differently_and_stay_stable(self):
        # A tiled slope has many tiny polygons but a small number of cartographic
        # regions. Their true shared-edge contacts must never use the same color.
        faces = [np.array([(x, y, z), (x + 8, y, z), (x + 8, y, z + 8), (x, y, z + 8)], float)
                 for y in (0, 16) for x in range(0, 96, 8) for z in range(0, 96, 8)]
        def partition(items):
            vertices = np.concatenate(items)
            starts = np.arange(0, len(vertices) + 1, 4)
            return partition_surface(items, vertices, starts)
        ids, colors, graph, boundaries, _ = partition(faces)
        self.assertLess(len(colors), len(faces) // 2)
        self.assertTrue(any(graph))
        self.assertGreater(len(set(colors)), 1)
        for region, neighbors in enumerate(graph):
            for other in neighbors:
                self.assertNotEqual(colors[region], colors[other])
        reverse = partition(list(reversed(faces)))
        np.testing.assert_array_equal(colors[ids], reverse[1][reverse[0]][::-1])
        self.assertLess(sum(map(len, boundaries)), len(faces) * 4)

    def test_transparent_frame_preserves_opaque_marker_and_taller_section(self):
        sample = {"valid": True, "scene": self.r.scene_id, "position": {"x": 15, "y": 4, "z": -20}}
        image = self.r.render(sample)
        self.assertEqual(image.mode, "RGBA")
        self.assertEqual(image.size, (960, H))
        self.assertLess(image.getpixel((0, 0))[3], 40)
        self.assertGreaterEqual(SECTION[3] - SECTION[1], 200)
        self.assertGreaterEqual(self.r.height_gain, 1.6)
        box = self.r.section_box
        point = ((box[0] + box[2]) * .5, box[1] + (box[3] - box[1]) * .54)
        self.assertEqual(image.getpixel(tuple(map(round, point)))[3], 255)

    def test_focus_raster_and_neighbor_world_coordinates_share_exact_transform(self):
        r = self.r
        player = np.array([15., 4., -20.])
        neighbor = np.array([17., 7., -18.])
        color = (22, 238, 173, 255)
        patches = []
        for name, box, world_xy in (
            ('_iso_mesh', r.iso_box, r.iso_scale * (r.iso_axes @ neighbor) + r.iso_center),
            ('_profile_mesh', r.section_box, r._section_xy(neighbor[2], neighbor[1])),
        ):
            raster = Image.new('RGBA', ((box[2] - box[0]) * 2, (box[3] - box[1]) * 2))
            point = (world_xy - box[:2]) * 2
            ImageDraw.Draw(raster).ellipse((*tuple(point - 5), *tuple(point + 5)), fill=color)
            patches.append(patch.object(r, name, raster))
        with patches[0], patches[1]:
            image = r.full.copy()
            r._focused_views(image, player)
        delta = neighbor - player
        expected_delta = (r.iso_axes @ delta * r.iso_scale * r.follow_zoom,
                          np.array([delta[2] * r.z_scale, -delta[1] * r.y_scale]) * r.follow_zoom)
        for box, shift in zip((r.iso_box, r.section_box), expected_delta):
            anchor = np.array([(box[0] + box[2]) * .5, box[1] + (box[3] - box[1]) * .54])
            self.assertEqual(image.getpixel(tuple(map(round, anchor + shift))), color)

    def test_live_focus_reuses_mesh_cache_and_keeps_small_marker(self):
        r = self.r
        with patch.object(r, '_paint_mesh', side_effect=AssertionError('live view rebuilt geometry')):
            for y in (4, 6):
                image = r.render({'valid': True, 'scene': r.scene_id, 'position': {'x': 15, 'y': y, 'z': -20}})
                box = r.iso_box
                x, at = map(round, ((box[0] + box[2]) * .5, box[1] + (box[3] - box[1]) * .54))
                self.assertEqual(image.getpixel((x, at)), ImageColor.getrgb(GOLD) + (255,))
                self.assertNotEqual(image.getpixel((x + 8, at)), ImageColor.getrgb(GOLD) + (255,))

    def test_header_toolbar_spaces_are_clear_even_with_long_compact_title(self):
        full = self.r.render()
        self.assertTrue(np.all(np.asarray(full.crop(HEADER_TOOLS)) == BG))
        with patch.object(self.r, 'display_name', '非常长的地下测试地图名称' * 3):
            compact = self.r.render(compact=True, width=480)
        self.assertTrue(np.all(np.asarray(compact.crop(COMPACT_HEADER_TOOLS)) == BG))

    def test_t_junction_between_tile_regions_is_a_color_adjacency(self):
        faces = [np.array([(0, 0, 0), (24, 0, 0), (24, 0, 40), (0, 0, 40)]),
                 np.array([(24, 0, 10), (40, 0, 10), (40, 0, 20), (24, 0, 20)])]
        # No exact vertex is shared; the short edge touches the middle of a long edge.
        ids, colors, graph, _, _ = partition_surface(faces, np.concatenate(faces), np.array([0, 4, 8]))
        self.assertNotEqual(ids[0], ids[1])
        self.assertIn(ids[1], graph[ids[0]])
        self.assertNotEqual(colors[ids[0]], colors[ids[1]])

    def test_lazy_loading_and_pending_state_never_draw_previous_floor(self):
        calls = []

        def load(tier):
            calls.append(tier)
            return Image.new("RGBA", (120, 120), "darkred")

        scene = SimpleNamespace(
            scene_id="b",
            display_name="地图",
            tier_names={1001: "楼层"},
            faces=self.r.faces,
            triangles=self.r.tri,
            map_uv=lambda x, z: (x / 40, -z / 40),
        )
        r = SceneRenderer(
            scene, Image.new("RGBA", (120, 120), "navy"), tier_loader=load
        )
        self.assertFalse(r.layer_ready(1001))
        r.prepare_layer(1001)
        r.prepare_layer(1001)
        self.assertEqual(calls, [1001])
        self.assertIsNone(r.tier)
        r.set_layer(1001)
        sample = {"valid": True, "scene": "b", "position": {"x": 15, "y": 4, "z": -20}}
        pending = r.render({**sample, "display_layer_status": "loading"})
        r.set_layer(None)
        unknown = r.render({**sample, "display_layer_status": "unknown"})
        self.assertIsNone(
            ImageChops.difference(
                pending.crop(r.plan_box), unknown.crop(r.plan_box)
            ).getbbox()
        )

    def test_large_frame_is_native_pixels_with_small_marker_and_capped_text(self):
        r=self.r
        sample={"valid":True,"scene":r.scene_id,"position":{"x":15,"y":4,"z":-20}}
        original=Image.Image.resize
        def resized(image,size,*args,**kwargs):
            self.assertFalse(image.size==(960,600) and size[0]>960,"Final frame was an enlarged 960px canvas")
            return original(image,size,*args,**kwargs)
        with patch.object(Image.Image,"resize",resized), patch("quarry_renderer.font",wraps=__import__("quarry_renderer").font) as fonts:
            image=r.render(sample,width=1620)
        self.assertEqual(image.size,(1620,1012))
        self.assertLessEqual(max(call.args[0] for call in fonts.call_args_list),23)
        box=r.native_layout(1620)["iso"]
        x,y=map(round,((box[0]+box[2])*.5,box[1]+(box[3]-box[1])*.54))
        self.assertEqual(image.getpixel((x,y)),ImageColor.getrgb(GOLD)+(255,))
        self.assertNotEqual(image.getpixel((x+8,y)),ImageColor.getrgb(GOLD)+(255,))

    def test_rotation_marker_uses_world_xyz_and_frozen_anchor_then_reset_follows(self):
        r=self.r;anchor=np.array([15.,4.,-20.]);player=np.array([17.,6.,-18.])
        sample={"valid":True,"scene":r.scene_id,"position":dict(zip("xyz",player))}
        view=(90.,20.,1.4,False,tuple(anchor))
        image=r.render(sample,viewport=view,editable=True)
        theta=math.radians(120);pitch=math.radians(56.86989765)
        right,down=r.plan_axes
        horizontal=math.cos(theta)*right+math.sin(theta)*down
        vertical=(-math.sin(theta)*right+math.cos(theta)*down)*math.sin(pitch)
        axes=np.array([[horizontal[0],0,horizontal[1]],[vertical[0],-r.height_gain*math.cos(pitch)/.8,vertical[1]]])
        box=r.iso_box;screen=np.array([(box[0]+box[2])*.5,box[1]+(box[3]-box[1])*.54])
        expected=screen+(axes@(player-anchor))*r.iso_scale*r.follow_zoom*1.4
        self.assertEqual(image.getpixel(tuple(map(round,expected))),ImageColor.getrgb(GOLD)+(255,))
        reset=r.render(sample,viewport=(0,0,1,True,None))
        self.assertEqual(reset.getpixel(tuple(map(round,screen))),ImageColor.getrgb(GOLD)+(255,))
        np.testing.assert_allclose(r.orbit_axes((360,0,1,True,None)),r.iso_axes)

    def test_submitted_layer_snapshot_survives_other_thread_layer_switch_at_both_sizes(self):
        r=self.r;r.set_layer(18);snapshot=r.capture_layer()
        before={w:r.render(width=w,layer_snapshot=snapshot) for w in (160,960)}
        r.set_layer(None)
        for width in (160,960):
            current=r.render(width=width,layer_snapshot=snapshot)
            # This regression concerns the submitted floor artwork. GPU MSAA can
            # round a few side-edge coverage samples differently after RT resize.
            source_width=max(280,width)
            box=tuple(round(p*width/source_width) for p in r.native_layout(source_width)["plan"])
            box=(box[0]+2,box[1]+2,box[2]-2,box[3]-2)
            self.assertIsNone(ImageChops.difference(before[width].crop(box),current.crop(box)).getbbox(alpha_only=False))
        self.assertIsNotNone(ImageChops.difference(before[960].crop(r.plan_box),r.render().crop(r.plan_box)).getbbox(alpha_only=False))

    def test_gpu_failure_closes_once_and_keeps_real_cpu_geometry(self):
        from unittest.mock import Mock
        r=self.r;gpu=Mock();gpu.render.side_effect=RuntimeError("fixture device removed")
        sample={"valid":True,"scene":r.scene_id,"position":{"x":15,"y":4,"z":-20}}
        with patch.object(r,"_gpu",gpu),patch.object(r,"_gpu_frame",None),patch.object(r,"_gpu_error",None), \
             patch("native_map_gpu.GpuScene") as factory:
            for yaw in (0,30):
                image=r.render(sample,viewport=(yaw,0,1,True,None))
                self.assertGreater(np.asarray(image.crop(r.iso_box)).std(),5)
            gpu.close.assert_called_once()
            gpu.render.assert_called_once()
            factory.assert_not_called()
            self.assertIn("device removed",r._gpu_error)

    def test_mouse_anchored_zoom_keeps_the_same_world_point_under_the_cursor(self):
        r=self.r;anchor=np.array([15.,4.,-20.]);box=r.iso_box
        size=np.array([box[2]-box[0],box[3]-box[1]],float)
        q=np.array([.12,-.06]);pan=np.array([.03,.02]);ratio=1.3
        first=(25.,10.,1.,False,tuple(anchor),*pan)
        axes=r.orbit_axes(first)
        shift=np.linalg.solve(axes[:,[0,2]],(q-pan)*size/(r.iso_scale*r.follow_zoom))
        world=anchor.copy();world[[0,2]]+=shift
        sample={"valid":True,"scene":r.scene_id,"position":dict(zip("xyz",world))}
        second=(25.,10.,ratio,False,tuple(anchor),*(q-ratio*(q-pan)))
        cursor=np.array([box[0]+size[0]*.5,box[1]+size[1]*.54])+q*size
        for view in (first,second):
            image=r.render(sample,viewport=view)
            self.assertEqual(image.getpixel(tuple(map(round,cursor))),ImageColor.getrgb(GOLD)+(255,))

    def test_free_rotation_full_turn_depth_and_cpu_order_do_not_flip_at_poles(self):
        r=self.r;old=(0.,0.,1.,True,None,0.,0.)
        identity=(*old,IDENTITY)
        np.testing.assert_array_equal(r.orbit_axes(identity),r.iso_axes)
        q=drag_orientation(IDENTITY,0,300,500,300)
        below=(*old,q);axes=r.orbit_axes(below)
        self.assertLess(camera_depth_axis(axes,r.camera_handedness)[1],0)
        full=(*old,drag_orientation(IDENTITY,0,600,500,300))
        np.testing.assert_allclose(r.orbit_axes(full),r.iso_axes,atol=1e-12)
        r._cpu_angle_data=None
        with patch.object(r,"_gpu",None):
            r._detail_raster("iso",(200,160),1.,np.array([100.,80.]),axes=axes)
        order=r._cpu_angle_data[1]["order"]
        # Two world-horizontal fixture floors: viewed from below, the lower
        # floor must be painted last. This uses the actual CPU fallback path.
        self.assertLess(r.face_centers[order[-1],1],r.face_centers[order[0],1])

    def test_mouse_center_zoom_and_follow_preserve_free_orientation(self):
        r=self.r;anchor=np.array([15.,4.,-20.]);layout=r.native_layout(960)
        q=drag_orientation(drag_orientation(IDENTITY,280,320,500,300),-120,40,500,300)
        first=(0.,0.,1.,False,tuple(anchor),.03,.02,q)
        cursor_fraction=np.array([.12,-.06]);ratio=1.3
        box=layout["iso"];size=np.array([box[2]-box[0],box[3]-box[1]])
        axes=r.orbit_axes(first);scale,offset=r.native_transforms(layout,anchor,first)[0]
        cursor=np.array([box[0]+size[0]*.5,box[1]+size[1]*.54])+cursor_fraction*size
        world=np.linalg.pinv(axes)@((cursor-offset)/scale)
        second=(*first[:2],ratio,*first[3:5],*(cursor_fraction-ratio*(cursor_fraction-np.array(first[5:7]))),q)
        for view in (first,second):
            s,o=r.native_transforms(layout,anchor,view)[0]
            np.testing.assert_allclose(r.orbit_axes(view)@world*s+o,cursor,atol=1e-8)
        following=(*second[:3],True,None,0.,0.,q)
        moved=anchor+np.array([2.,6.,-3.]);s,o=r.native_transforms(layout,moved,following)[0]
        np.testing.assert_array_equal(r.orbit_axes(following),axes)
        np.testing.assert_allclose(axes@moved*s+o,[box[0]+size[0]*.5,box[1]+size[1]*.54],atol=1e-8)

    def test_rotation_changes_constants_without_reuploading_gpu_geometry(self):
        r=self.r;r._ensure_gpu()
        if r._gpu is None:self.skipTest(r._gpu_error)
        handle=r._gpu.handle;geometry_bytes=r._gpu.info()["geometry_bytes"]
        sample={"valid":True,"scene":r.scene_id,"position":{"x":15,"y":4,"z":-20}}
        for dy in (0,160,300,430):
            q=drag_orientation(IDENTITY,40,dy,500,300)
            r.render(sample,viewport=(0.,0.,1.,True,None,0.,0.,q))
            self.assertEqual(r._gpu.handle,handle)
            self.assertEqual(r._gpu.info()["geometry_bytes"],geometry_bytes)

    def test_hiding_plan_uses_full_width_without_rendering_atlas_and_preserves_view(self):
        r=self.r;sample={"valid":True,"scene":r.scene_id,"position":{"x":15,"y":4,"z":-20}}
        q=drag_orientation(IDENTITY,70,230,500,300)
        shown=(0.,0.,1.7,True,None,0.,0.,q)
        hidden=(*shown,False)
        before=r.render(sample,width=960,viewport=shown)
        r._static_frame=None;r._native_bases.clear()
        with patch.object(r,"_atlas_raster",side_effect=AssertionError("Hidden atlas was rendered")):
            image=r.render(sample,width=960,viewport=hidden)
        layout=r.native_layout(960,False);wide=layout["iso"]
        self.assertFalse(layout["show_plan"])
        self.assertEqual(image.size,before.size)
        self.assertEqual(layout["iso_frame"][0],14)
        self.assertEqual(layout["section_frame"][0],14)
        self.assertGreater(wide[2]-wide[0],r.native_layout(960)["iso"][2]-r.native_layout(960)["iso"][0])
        projected=r.project_iso(960,sample,hidden)
        np.testing.assert_allclose(projected["normalized"],[.5,.54],atol=1e-12)
        self.assertEqual(image.getpixel(tuple(map(round,projected["point"]))),ImageColor.getrgb(GOLD)+(255,))
        np.testing.assert_array_equal(r.orbit_axes(shown),r.orbit_axes(hidden))
        # Restoring the panel rebuilds its layout cache without changing tier,
        # camera orientation or 1.7x zoom; compare the exact native atlas pixels.
        restored=r.render(sample,width=960,viewport=shown)
        box=r.native_layout(960)["plan"]
        self.assertIsNone(ImageChops.difference(before.crop(box),restored.crop(box)).getbbox(alpha_only=False))
        for w in (480,960,1620):
            rect=r.iso_content_rect(w,False,False);layout=r.native_layout(w,False)
            self.assertEqual(rect,layout_iso_rect(w,False,False))

    def test_hidden_plan_preference_keeps_compact_or_plan_only_scene_usable(self):
        r=self.r;view=(0.,0.,1.,True,None,0.,0.,IDENTITY,False)
        compact=r.render(width=480,compact=True,viewport=view)
        self.assertGreater(np.asarray(compact)[:,:256,:3].std(),5)
        scene=SimpleNamespace(scene_id="plan_only",display_name="底图关卡",tier_names={},faces=[],triangles=[],
                              map_uv=lambda x,z:(x/40,-z/40))
        only=SceneRenderer(scene,Image.new("RGBA",(120,120),"navy"))
        self.assertTrue(only.native_layout(960,False)["show_plan"])
        with patch.object(only,"_atlas_raster",wraps=only._atlas_raster) as draw:
            image=only.render(width=960,viewport=view)
            self.assertEqual(draw.call_count,1)
        self.assertEqual(image.size,(960,600))

    def test_all_seven_view_combinations_use_nonoverlapping_frames_and_visible_player_markers(self):
        r=self.r;xyz=np.array([15.,4.,-20.])
        sample={"valid":True,"scene":r.scene_id,"position":dict(zip("xyz",xyz))}
        q=drag_orientation(IDENTITY,70,230,500,300)
        for width in (480,960,1620):
            for mask in range(1,8):
                with self.subTest(width=width,mask=mask):
                    viewport=(0.,0.,1.3,True,None,0.,0.,q,mask)
                    layout=r.native_layout(width,view_mask=mask)
                    image=r.render(sample,width=width,viewport=viewport)
                    self.assertEqual(layout["view_mask"],mask)
                    frames=[layout[key] for key in ("atlas","iso_frame","section_frame") if layout[key] is not None]
                    self.assertEqual(len(frames),mask.bit_count())
                    for i,a in enumerate(frames):
                        self.assertLess(a[0],a[2]);self.assertLess(a[1],a[3])
                        self.assertGreaterEqual(a[0],0);self.assertLessEqual(a[2],width)
                        for b in frames[i+1:]:
                            self.assertTrue(a[2]<=b[0] or b[2]<=a[0] or a[3]<=b[1] or b[3]<=a[1])
                    if len(frames)==1:
                        margin=max(4,round(14*min(1.,width/960)))
                        self.assertEqual((frames[0][0],frames[0][2]),(margin,width-margin))
                    points=[]
                    if mask&1:points.append(layout["plan_scale"]*(r.plan_axes@xyz[[0,2]])+layout["plan_center"])
                    (isc,iof),(ssc,sof)=r.native_transforms(layout,xyz,viewport)
                    if mask&2:
                        points.append(r.orbit_axes(viewport)@xyz*isc+iof)
                        self.assertEqual(r.iso_content_rect(width,view_mask=mask),layout_iso_rect(width,view_mask=mask))
                    else:
                        self.assertIsNone(isc);self.assertIsNone(iof)
                        self.assertIsNone(r.iso_content_rect(width,view_mask=mask))
                        self.assertIsNone(r.project_iso(width,sample,viewport))
                        self.assertIsNone(r.edge_indicator(width,sample,viewport))
                    if mask&4:points.append(xyz[[2,1]]*[1,-1]*ssc+sof)
                    else:self.assertIsNone(ssc);self.assertIsNone(sof)
                    for point in points:
                        self.assertEqual(image.getpixel(tuple(map(round,point))),ImageColor.getrgb(GOLD)+(255,))

    def test_hidden_views_do_no_raster_work_and_toggling_restores_exact_output(self):
        r=self.r;sample={"valid":True,"scene":r.scene_id,"position":{"x":15.,"y":4.,"z":-20.}}
        q=drag_orientation(IDENTITY,40,100,500,300)
        original_view=(0.,0.,1.7,True,None,0.,0.,q,7)
        original=r.render(sample,viewport=original_view)
        for mask in range(1,8):
            r._static_frame=None;r._native_bases.clear()
            with patch.object(r,"_atlas_raster",wraps=r._atlas_raster) as plan, \
                 patch.object(r,"_native_iso",wraps=r._native_iso) as iso, \
                 patch.object(r,"_native_profile",wraps=r._native_profile) as section:
                r.render(sample,viewport=(*original_view[:8],mask))
                self.assertEqual(plan.call_count,bool(mask&1))
                self.assertEqual(iso.call_count,bool(mask&2))
                self.assertEqual(section.call_count,bool(mask&4))
        restored=r.render(sample,viewport=original_view)
        self.assertIsNone(ImageChops.difference(original,restored).getbbox(alpha_only=False))

    def test_unavailable_views_fallback_to_plan_without_mutating_requested_view(self):
        r=self.r;view=(0.,0.,1.4,False,(15.,4.,-20.),.1,-.2,IDENTITY,4)
        scene=SimpleNamespace(scene_id="only_plan",display_name="底图关卡",tier_names={},faces=[],triangles=[],
                              map_uv=lambda x,z:(x/40,-z/40))
        only=SceneRenderer(scene,Image.new("RGBA",(120,120),"navy"))
        layout=only.native_layout(960,view_mask=4)
        self.assertEqual(layout["view_mask"],1)
        self.assertIsNone(layout["iso"]);self.assertIsNone(layout["section"])
        self.assertEqual(only.render(width=960,viewport=view).size,(960,600))
        with patch.object(r,"_native_iso",side_effect=AssertionError("tiny ISO rendered")), \
             patch.object(r,"_native_profile",side_effect=AssertionError("tiny section rendered")):
            self.assertEqual(r.render(width=200,viewport=view).size,(200,125))
        self.assertEqual(view[-1],4)

    def test_orbit_reuses_unchanged_plan_section_and_footer_without_freezing_the_marker(self):
        r=self.r;sample={"valid":True,"scene":r.scene_id,"position":{"x":15,"y":4,"z":-20}}
        first=r.render(sample,viewport=(0,0,1,True,None))
        with patch.object(r,"_native_profile",side_effect=AssertionError("orbit rebuilt unchanged profile")), \
             patch.object(r,"_native_footer",side_effect=AssertionError("orbit rebuilt unchanged footer")):
            second=r.render(sample,viewport=(35,10,1,True,None))
        left=np.asarray(first).copy();right=np.asarray(second).copy()
        x,y,rgt,bottom=r.iso_box;left[y:bottom,x:rgt]=0;right[y:bottom,x:rgt]=0
        np.testing.assert_array_equal(left,right)
        self.assertIsNotNone(ImageChops.difference(first.crop(r.iso_box),second.crop(r.iso_box)).getbbox(alpha_only=False))

    def test_native_and_geometry_atlas_outside_pixels_keep_low_alpha_without_blue_fill(self):
        r=self.r
        # Put the entire requested viewport far beyond either actual resource.
        for atlas,padding in ((r._surface[0],(16,24,28,36)),(None,PANEL)):
            with self.subTest(native_art=atlas is not None):
                raster=r._atlas_raster((0,0,12,8),np.array([-10000.,-10000.]),1.,atlas)
                self.assertEqual(raster.mode,"RGBA")
                pixels=np.asarray(raster)
                np.testing.assert_array_equal(pixels[:,:,3],np.full((8,12),padding[3],dtype=np.uint8))
                # 8-bit RGBa introduces at most three color levels of rounding at
                # this low alpha, but cannot brighten the fill into cyan/blue.
                np.testing.assert_allclose(pixels[:,:,:3],np.tile(padding[:3],(8,12,1)),atol=3)
                self.assertGreater(pixels[0,0,3],0)  # Retain unlocked-window hit coverage.

    def test_edge_arrow_is_clamped_inside_panel_and_points_toward_actual_offscreen_position(self):
        rect=(100,50,300,180)
        for point in ((600,140),(0,140),(250,-200),(250,450),(800,-300)):
            with self.subTest(point=point):
                indicator=iso_edge_indicator_for_point(point,rect)
                self.assertIsNotNone(indicator)
                x,y,w,h=indicator["hit_rect"]
                self.assertGreaterEqual(x,rect[0]);self.assertGreaterEqual(y,rect[1])
                self.assertLessEqual(x+w,rect[0]+rect[2]);self.assertLessEqual(y+h,rect[1]+rect[3])
                for px,py in indicator["triangle"]:
                    self.assertTrue(x<=px<x+w and y<=py<y+h)
                expected=np.array(point)-[250,140]
                expected=expected/np.linalg.norm(expected)
                np.testing.assert_allclose(indicator["direction"],expected)
                image=Image.new("RGBA",(500,300))
                self.r.draw_edge_indicator(image,indicator,editable=True)
                self.assertEqual(image.getpixel(tuple(map(round,indicator["center"]))),ImageColor.getrgb(GOLD)+(255,))
        self.assertIsNone(iso_edge_indicator_for_point((250,140),rect))
        self.assertIsNone(iso_edge_indicator_for_point((float("nan"),140),rect))

    def test_edge_projection_uses_displayed_camera_and_resize_pixels_without_reading_geometry(self):
        r=self.r
        old={"valid":True,"scene":r.scene_id,"position":{"x":15.,"y":4.,"z":-20.}}
        current={**old,"position":{"x":115.,"y":4.,"z":-20.}}
        view=(20.,10.,1.3,True,None,0.,0.)
        with patch.object(r,"_prepare_detail_data",side_effect=AssertionError("projection read geometry")), \
             patch.object(r,"_native_iso",side_effect=AssertionError("projection drew GPU")):
            native=r.project_iso(960,current,view,view_sample=old)
            scaled=r.project_iso(960,current,view,display_size=(1440,900),view_sample=old)
            indicator=r.edge_indicator(960,current,view,display_size=(1440,900),view_sample=old)
        box=np.array(r.iso_box)
        center=np.array([(box[0]+box[2])*.5,box[1]+(box[3]-box[1])*.54])
        expected=center+r.orbit_axes(view)@np.array([100.,0,0])*r.iso_scale*r.follow_zoom*1.3
        np.testing.assert_allclose(native["point"],expected)
        np.testing.assert_allclose(scaled["point"],expected*1.5)
        np.testing.assert_allclose(scaled["rect"],np.array(native["rect"])*1.5)
        self.assertIsNotNone(indicator)
        self.assertEqual(indicator["hit_rect"][2:],(80,24))
        self.assertIsNone(r.project_iso(960,{**current,"scene":"previous"},view))

    def test_worker_can_omit_arrow_for_exact_presentation_overlay_without_geometry_rebuild(self):
        r=self.r;sample={"valid":True,"scene":r.scene_id,"position":{"x":15.,"y":4.,"z":-20.}}
        view=(20.,10.,2.,False,(15.,4.,-20.),2.,0.)
        raw=r.render(sample,viewport=view,editable=True,edge_indicator=False)
        indicator=r.edge_indicator(960,sample,view)
        self.assertIsNotNone(indicator)
        overlaid=r.draw_edge_indicator(raw.copy(),indicator,editable=True)
        rendered=r.render(sample,viewport=view,editable=True)
        self.assertIsNone(ImageChops.difference(overlaid,rendered).getbbox(alpha_only=False))
        difference=ImageChops.difference(raw,overlaid).getbbox(alpha_only=False)
        x,y,w,h=indicator["hit_rect"]
        self.assertTrue(x<=difference[0]<difference[2]<=x+w)
        self.assertTrue(y<=difference[1]<difference[3]<=y+h)
        larger=r.edge_indicator(1620,sample,view)
        self.assertEqual(larger["hit_rect"][2:],(w,h))

    def test_resumed_follow_keeps_orbit_and_zoom_while_centering_each_new_position(self):
        r=self.r
        manual=(45.,20.,2.,False,(15.,4.,-20.),.2,-.1)
        following=(45.,20.,2.,True,None,0.,0.)
        np.testing.assert_array_equal(r.orbit_axes(manual),r.orbit_axes(following))
        box=r.iso_box;center=np.array([(box[0]+box[2])*.5,box[1]+(box[3]-box[1])*.54])
        for x in (17.,24.):
            sample={"valid":True,"scene":r.scene_id,"position":{"x":x,"y":4.,"z":-20.}}
            projected=r.project_iso(960,sample,following)
            np.testing.assert_allclose(projected["point"],center)
            self.assertIsNone(r.edge_indicator(960,sample,following))
            image=r.render(sample,viewport=following)
            self.assertEqual(image.getpixel(tuple(map(round,center))),ImageColor.getrgb(GOLD)+(255,))


class MechanismRendererTests(unittest.TestCase):
    def renderer(self,markers):
        faces=[((0,y,-100),(100,y,-100),(100,y,0),(0,y,0)) for y in (0,20)]
        scene=SimpleNamespace(scene_id="test_mechanisms",display_name="机关位置测试",tier_names={3:"地下层"},
                              faces=faces,triangles=[(f[0],f[i],f[i+1]) for f in faces for i in (1,2)],
                              map_uv=lambda x,z:(x/100,-z/100),mechanisms=tuple(markers))
        renderer=SceneRenderer(scene,Image.new("RGBA",(128,128),(20,32,38,100)))
        self.addCleanup(lambda: renderer._gpu.close() if renderer._gpu else None)
        return renderer

    def test_mechanisms_use_all_three_exact_world_projections_and_keep_player_visible(self):
        from mechanism_source import Mechanism,MechanismTarget
        kinds=("rope","jump","lift","bridge","platform","portal","door","switch","obstacle","puzzle","device","exit")
        records=[Mechanism(str(i),kind,"测试机关",(15.+(i%4)*20,4.+(i//4)*8,-15.-(i//4)*30),
                           targets=(MechanismTarget("another_scene"),)) for i,kind in enumerate(kinds)]
        records.append(Mechanism("at_player","portal","脚下装置",(50.,4.,-50.)))
        r=self.renderer(records);xyz=np.array([50.,4.,-50.]);layout=r.native_layout(960)
        view=(0.,0.,.65,True,None,0.,0.,drag_orientation(IDENTITY,30,20,500,300),7)
        (isc,iof),(ssc,sof)=r.native_transforms(layout,xyz,view)
        projections=(("plan",layout["plan_scale"],layout["plan_center"],None,r._mechanism_plan),
                     ("iso",isc,iof,r.orbit_axes(view),r._mechanism_xyz@r.orbit_axes(view).T),
                     ("section",ssc,sof,None,r._mechanism_section))
        sample={"valid":True,"scene":r.scene_id,"position":dict(zip("xyz",xyz))}
        image=r.render(sample,viewport=view)
        for panel,scale,offset,axes,world in projections:
            with self.subTest(panel=panel):
                layer,entries=r._mechanism_layer(panel,layout[panel],scale,offset,xyz,None,axes)
                self.assertGreater(len(entries),0)
                expected=world*scale+offset-layout[panel][:2]
                for index,point,_count,_same in entries:np.testing.assert_allclose(point,expected[index])
                player=(r.plan_axes@xyz[[0,2]] if panel=="plan" else xyz[[2,1]]*[1,-1] if panel=="section" else axes@xyz)*scale+offset
                self.assertEqual(image.getpixel(tuple(map(round,player))),ImageColor.getrgb(GOLD)+(255,))
                # Static target scene IDs alone must not create guessed routes.
                self.assertEqual(layer.getpixel((0,0)),(0,0,0,0))

    def test_tier_priority_height_context_caching_and_invalid_position_filter(self):
        from mechanism_source import Mechanism
        records=[Mechanism("same","lift","同层升降",(20.,50.,-20.),tier_index=3),
                 Mechanism("other","lift","其它楼层",(50.,4.,-40.),tier_index=8),
                 Mechanism("unknown","jump","高处弹射",(70.,30.,-70.)),
                 Mechanism("invalid","device","无效",(float("nan"),0.,0.))]
        r=self.renderer(records);box=(0,0,400,400);xyz=np.array([50.,4.,-50.])
        first=r._mechanism_layer("plan",box,3.,np.array([20.,20.]),xyz,3)
        self.assertEqual(len(r.mechanisms),3)
        self.assertEqual({r.mechanisms[i].id:same for i,_p,_c,same in first[1]},
                         {"same":True,"other":False,"unknown":False})
        builds=r.mechanism_stats["builds"]
        second=r._mechanism_layer("plan",box,3.,np.array([20.,20.]),xyz+[12.,0.,17.],3)
        self.assertIs(second,first)
        self.assertEqual(r.mechanism_stats["builds"],builds)
        self.assertGreater(r.mechanism_stats["hits"],0)
        changed=r._mechanism_layer("plan",box,3.,np.array([20.,20.]),xyz,8)
        self.assertFalse(next(same for i,_p,_c,same in changed[1] if r.mechanisms[i].id=="same"))

    def test_dense_locations_are_culled_grouped_and_labels_bounded_inside_panel(self):
        from mechanism_source import Mechanism
        records=[Mechanism(str(i),"device","交互装置",(float(i%100),4.,-float(i//100))) for i in range(10000)]
        records.append(Mechanism("outside","portal","图外传送",(99999.,4.,99999.)))
        r=self.renderer(records);image=Image.new("RGBA",(480,320));box=(40,30,440,290)
        r._draw_mechanisms(image,"plan",box,2.2,np.array([60.,40.]),np.array([50.,4.,-50.]),None)
        self.assertLessEqual(r.mechanism_stats["drawn"],650)
        self.assertLessEqual(r.mechanism_stats["labels"],4)
        layer,entries=r._mechanism_layer("plan",box,2.2,np.array([60.,40.]),np.array([50.,4.,-50.]),None)
        self.assertTrue(any(count>1 for _index,_point,count,_same in entries))
        self.assertFalse(any(r.mechanisms[index].id=="outside" for index,_point,_count,_same in entries))
        left,top,right,bottom=image.getbbox()
        self.assertTrue(box[0]<=left<right<=box[2] and box[1]<=top<bottom<=box[3])


if __name__ == "__main__":
    unittest.main()
