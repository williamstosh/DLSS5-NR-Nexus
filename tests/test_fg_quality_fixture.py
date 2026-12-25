import importlib.util
import unittest
from pathlib import Path
import numpy as np

spec=importlib.util.spec_from_file_location("fixture",Path(__file__).resolve().parents[1]/"tools/fg_quality_fixture.py")
fixture=importlib.util.module_from_spec(spec);spec.loader.exec_module(fixture)

class AnalyticScenes(unittest.TestCase):
    def test_temporal_continuity(self):
        for scene in fixture.SCENES:
            a=fixture.render(96,64,1,scene);b=fixture.render(96,64,2,scene)
            self.assertEqual(a.shape,(64,96,3))
            self.assertTrue(np.isfinite(a).all() and np.all((a>=0)&(a<=1)))
            self.assertGreater(np.abs(a-b).mean(),.001)
            self.assertTrue(np.array_equal(a,fixture.render(96,64,1,scene)))
    def test_static_hud_center(self):
        a=fixture.render(96,64,0,"hud");b=fixture.render(96,64,4,"hud")
        self.assertTrue(np.array_equal(a[32,48],b[32,48]))
    def test_layout(self):
        x=np.ones((3,4,3))
        self.assertTrue(np.all(fixture.encoded(x,"RGBA8")==255))
        self.assertTrue(np.all(fixture.encoded(x,"RGB10A2")==0xffffffff))

if __name__=="__main__":
    unittest.main()
