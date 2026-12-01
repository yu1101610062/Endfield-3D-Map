"""Screen-space rotation direction, continuity and orientation invariants."""
import math
import unittest

import numpy as np

from map_orbit import IDENTITY,drag_orientation,normalize_orientation,orientation_key,orientation_matrix,show_plan


class FreeRotation(unittest.TestCase):
    def test_front_follows_drag_at_default_upside_down_and_arbitrary_orientation(self):
        orientations=(IDENTITY,drag_orientation(IDENTITY,0,300,500,300),
                      drag_orientation(drag_orientation(IDENTITY,700,410,500,300),-120,50,500,300))
        for q in orientations:
            front=np.asarray(orientation_matrix(q)).T@np.array([0.,0.,1.])
            for dx,dy in ((30,0),(-30,0),(0,25),(0,-25),(20,15)):
                rotated=np.asarray(orientation_matrix(drag_orientation(q,dx,dy,500,300)))@front
                with self.subTest(q=q,dx=dx,dy=dy):
                    if dx:self.assertGreater(rotated[0]*dx,0)
                    if dy:self.assertGreater(rotated[1]*dy,0)
                    self.assertGreater(rotated[2],0)

    def test_full_vertical_turn_reaches_bottom_without_limits_and_returns_continuously(self):
        matrices=[np.asarray(orientation_matrix(drag_orientation(IDENTITY,0,n,400,300))) for n in range(0,601,3)]
        np.testing.assert_allclose(matrices[100]@np.array([0.,0.,1.]),[0,0,-1],atol=1e-12)
        np.testing.assert_allclose(matrices[-1],np.eye(3),atol=1e-12)
        self.assertLess(max(np.linalg.norm(b-a) for a,b in zip(matrices,matrices[1:])),.05)

    def test_many_screen_space_turns_preserve_orthonormal_frame(self):
        q=IDENTITY
        for i in range(1000):q=drag_orientation(q,5*math.sin(i),3*math.cos(i),300,200)
        matrix=np.asarray(orientation_matrix(q))
        self.assertAlmostEqual(sum(v*v for v in q),1,places=12)
        np.testing.assert_allclose(matrix@matrix.T,np.eye(3),atol=1e-12)
        self.assertAlmostEqual(np.linalg.det(matrix),1,places=12)

    def test_repeated_move_event_does_not_compound_drag_and_invalid_orientation_is_safe(self):
        start=drag_orientation(IDENTITY,30,25,500,300)
        self.assertEqual(drag_orientation(start,120,-60,500,300),drag_orientation(start,120,-60,500,300))
        self.assertEqual(orientation_key((0,0,1,True,None,0,0)),IDENTITY)
        for bad in ((0,0,0,0),(float('nan'),0,0,0),(1e308,1e308,1e308,1e308),(1,2),None):
            self.assertEqual(normalize_orientation(bad),IDENTITY)
        self.assertEqual(drag_orientation(start,0,0,0,300),normalize_orientation(start))

    def test_legacy_viewports_show_plan_and_explicit_flag_preserves_quaternion(self):
        old=(0.,0.,1.,True,None,0.,0.)
        q=drag_orientation(IDENTITY,30,40,500,300)
        self.assertTrue(show_plan(None));self.assertTrue(show_plan(old));self.assertTrue(show_plan((*old,q)))
        self.assertFalse(show_plan((*old,q,False)))
        self.assertEqual(orientation_key((*old,q,False)),orientation_key((*old,q)))


if __name__=='__main__':unittest.main()
