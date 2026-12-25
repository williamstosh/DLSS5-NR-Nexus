import importlib.util
import unittest
from pathlib import Path
import numpy as np
import torch
import lpips

spec = importlib.util.spec_from_file_location("quality", Path(__file__).resolve().parents[1]/"tools/frayxel-quality.py")
quality = importlib.util.module_from_spec(spec)
spec.loader.exec_module(quality)

class Metrics(unittest.TestCase):
    def test_analytic(self):
        x=np.full((32,32,3),.25,np.float32)
        y=np.full_like(x,.5)
        p,s,m=quality.psnr_ssim(x,y)
        self.assertAlmostEqual(m,.0625)
        self.assertAlmostEqual(p,12.0411998,places=5)
        self.assertAlmostEqual(s,(2*.25*.5+.0001)/(.25**2+.5**2+.0001),places=4)
        p,s,m=quality.psnr_ssim(x,x)
        self.assertEqual(m,0)
        self.assertAlmostEqual(s,1,places=5)
    def test_hdr_black_and_monotonic(self):
        code=np.stack([np.full((32,32,3),v,np.float32) for v in [0,.2,.4,.8,1]])
        values=[quality.display_rgb(x,"pq").mean() for x in code]
        self.assertEqual(values[0],0)
        self.assertTrue(all(a < b for a,b in zip(values,values[1:])))
        self.assertLessEqual(values[-1],1)
    def test_lpips(self):
        torch.set_num_threads(4)
        net=lpips.LPIPS(net="alex",version="0.1").eval()
        x=np.random.default_rng(42).random((64,64,3),dtype=np.float32)
        y=np.roll(x,4,axis=1)
        self.assertAlmostEqual(quality.perceptual(net,x,x,"srgb",512),0,places=7)
        self.assertGreater(quality.perceptual(net,x,y,"srgb",512),0)
        self.assertGreater(quality.perceptual(net,x,y,"pq",512),0)
if __name__=="__main__":
    unittest.main()
