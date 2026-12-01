"""Small independent GPU correctness cases; never acquire the game's device/window."""
import math
import unittest
from unittest.mock import patch

import numpy as np

from native_map_gpu import GpuScene,available,camera_depth_axis,validate_geometry
from map_orbit import IDENTITY,drag_orientation,orientation_matrix


def geometry(faces,colors):
    world=np.ascontiguousarray(np.concatenate(faces),dtype=np.float64)
    starts=np.r_[0,np.cumsum(list(map(len,faces)))].astype(np.int64)
    rgba=np.ascontiguousarray(colors,dtype=np.uint8)
    data={"world":world,"edges":np.empty((0,3),dtype=np.int64),"edge_starts":np.zeros(len(faces)+1,dtype=np.int64)}
    data.update({kind+"_rgba":rgba for kind in ("top","side","edge","profile")})
    return data,starts


class NativeGeometryValidation(unittest.TestCase):
    def test_rejects_nonfinite_wrong_dtype_noncontiguous_and_out_of_face_boundary(self):
        data,starts=geometry([np.array([(0,0,0),(1,0,0),(0,0,1)])],[(100,120,150,255)])
        self.assertEqual(validate_geometry(data,starts),1)
        for bad in (data["world"].astype(np.float32),data["world"][:,::-1],data["world"]*np.nan):
            with self.assertRaises(ValueError):validate_geometry({**data,"world":bad},starts)
        with self.assertRaises(ValueError):validate_geometry(data,np.array([0,4],dtype=np.int64))
        with self.assertRaises(ValueError):
            validate_geometry({**data,"edges":np.array([[0,3,1]],dtype=np.int64),"edge_starts":np.array([0,1],dtype=np.int64)},starts)


@unittest.skipUnless(available(),"Native hardware GPU helper is not built")
class NativeGpuPixels(unittest.TestCase):
    def scene(self,data,starts,lo,hi,**options):
        try:scene=GpuScene(data,starts,lo,hi,**options)
        except RuntimeError as exc:self.skipTest(str(exc))
        self.addCleanup(scene.close)
        self.assertTrue(scene.info()["hardware"])
        return scene

    def test_higher_overlapping_surface_occludes_lower_for_mirrored_axes_and_half_turn(self):
        quad=np.array([[-4.,0,-4],[4,0,-4],[4,0,4],[-4,0,4]])
        for mirror in (-1,1):
            for yaw in (0,180):
                with self.subTest(mirror=mirror,yaw=yaw):
                    theta=math.radians(30+yaw)
                    axes=np.array([[math.cos(theta),0,mirror*math.sin(theta)],[-math.sin(theta)*.6,-1,mirror*math.cos(theta)*.6]])
                    normal=camera_depth_axis(axes)
                    self.assertGreater(normal[1],0)
                    upper=quad+normal/normal[1]*2
                    data,starts=geometry([quad,upper],[(220,20,20,255),(20,20,220,255)])
                    lo,hi=data["world"].min(0),data["world"].max(0)
                    scene=self.scene(data,starts,lo,hi)
                    image=scene.render((128,128),axes,8,np.array([64.,64.]),lo,hi)
                    self.assertEqual(image.getpixel((64,64)),(20,20,220,255))

    def test_free_orbit_occlusion_below_horizon_and_upside_down_for_both_atlas_handedness(self):
        # Each pair overlaps exactly in projected XY. The blue polygon is
        # nearer the chosen camera, even below the artificial shadow plane.
        for mirror in (-1,1):
            base=np.array([[1.,0,0],[0,-.8,mirror*-.6],[0,.6,mirror*-.8]])
            sign=1. if np.cross(*base[:2])[1]>0 else -1.
            for degrees in (0,89.9,90.1,180,270,360):
                q=drag_orientation(IDENTITY,0,degrees/180*300,500,300)
                axes=(np.asarray(orientation_matrix(q))@base)[:2]
                normal=camera_depth_axis(axes,sign);normal/=np.linalg.norm(normal)
                xy=np.array([[-4.,-4],[4,-4],[4,4],[-4,4]])
                plane=xy@np.linalg.pinv(axes).T
                data,starts=geometry([plane-normal,plane+normal],[(220,20,20,255),(20,20,220,255)])
                lo,hi=data["world"].min(0),data["world"].max(0)
                scene=self.scene(data,starts,lo,hi,depth_handedness=sign)
                with self.subTest(mirror=mirror,degrees=degrees):
                    image=scene.render((128,128),axes,8,np.array([64.,64.]),lo,hi)
                    self.assertEqual(image.getpixel((64,64)),(20,20,220,255))
                scene.close()

    def test_msaa_edge_returns_straight_rgba_without_double_premultiplied_dark_fringe(self):
        triangle=np.array([[-4.13,0,-3.72],[4.29,0,-3.51],[-.37,0,4.16]])
        data,starts=geometry([triangle],[(120,160,200,255)])
        lo,hi=np.array([-5.,-100.,-5.]),np.array([5.,1.,5.])
        scene=self.scene(data,starts,lo,hi)
        image=scene.render((128,128),np.array([[1.,0,0],[0,-1,-.6]]),10,np.array([64.,64.]),lo,hi)
        if scene.info()["samples"]<2:self.skipTest("Adapter does not expose multisampling")
        pixels=np.asarray(image);edge=pixels[(pixels[:,:,3]>0)&(pixels[:,:,3]<255)]
        self.assertGreater(len(edge),10)
        # Coverage changes alpha, not the underlying straight RGB color.
        np.testing.assert_allclose(edge[:,:3],np.tile([120,160,200],(len(edge),1)),atol=3)
        self.assertTrue(np.all(pixels[pixels[:,:,3]==0,:3]==0))

    def test_render_targets_are_bounded_and_close_is_idempotent(self):
        data,starts=geometry([np.array([[-2.,0,-2],[2,0,-2],[0,0,2]])],[(80,160,200,255)])
        lo,hi=data["world"].min(0),data["world"].max(0)
        scene=self.scene(data,starts,lo,hi)
        for n in (96,128,160,192):
            scene.render((n,n),np.array([[1.,0,0],[0,-1,-.6]]),10,np.array([n/2,n/2]),lo,hi)
        info=scene.info()
        self.assertEqual(info["target_bytes"],(160**2+192**2)*(8*info["samples"]+8))
        scene.close();scene.close()
        with self.assertRaisesRegex(RuntimeError,"closed"):
            scene.render((128,128),np.zeros((2,3)),1,np.zeros(2),lo,hi)


if __name__=="__main__":unittest.main()
