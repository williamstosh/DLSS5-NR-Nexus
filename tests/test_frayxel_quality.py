import importlib.util
import sys
import unittest
from pathlib import Path
import numpy as np
import torch
import lpips

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
spec = importlib.util.spec_from_file_location("quality", Path(__file__).resolve().parents[1]/"tools/fg_quality.py")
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
    @unittest.skipIf(quality.cv2 is None, "optional equivalent OpenCV implementation unavailable")
    def test_fast_ssim_equivalence(self):
        rng=np.random.default_rng(451)
        a=rng.random((96,128,3),dtype=np.float32)
        flat=np.full_like(a,.3)
        impulse=flat.copy();impulse[35:37,52:54,:]=1
        for x,y in [(a,np.roll(a,4,axis=1)),(flat,flat+.0001),(flat,impulse),(a,a)]:
            fast=quality.psnr_ssim(x,y)
            ref=quality.psnr_ssim(x,y,quality.gaussian_reference)
            self.assertEqual(fast[0],ref[0])
            self.assertEqual(fast[2],ref[2])
            self.assertAlmostEqual(fast[1],ref[1],places=5)
    def test_exact_pixel_reuse_preserves_timings(self):
        old={"left":0,"right":2,"target":1,"phase":".5","phase_index":1,"mse":.01,
             "psnr_db":20.,"identical":False,"ssim":.8,"lpips":.15,"temporal_delta_mae":.11,"temporal_right_delta_mae":.11,"full_ms":"2"}
        identity={"source":"s","predictions":"p","timestamps":"t"}
        prior={"encoding":"srgb","input_sha256":identity,
               "manifest_keys":quality.manifest_keys([old]),"rows":[old],
               "excluded_nonuniform_groups":[]}
        row={"left":"0","right":"2","target":"1","phase":".5","full_ms":"1","producer_ms":".8"}
        groups=quality.validate_manifest([row],3,2,1)
        rows,_=quality.reuse_identical(prior,identity,[row],{"encoding":"srgb"},groups,[])
        self.assertEqual(rows[0]["mse"],old["mse"])
        self.assertEqual(rows[0]["full_ms"],"1")
        self.assertEqual(rows[0]["producer_ms"],".8")
        with self.assertRaises(ValueError):
            quality.reuse_identical(prior,{**identity,"predictions":"different"},[row],{"encoding":"srgb"},groups,[])
        with self.assertRaises(ValueError):
            quality.reuse_identical(prior,identity,[{**row,"phase":".4"}],{"encoding":"srgb"},groups,[])
        with self.assertRaises(ValueError):
            quality.reuse_identical({**prior,"rows":[]},identity,[row],{"encoding":"srgb"},groups,[])
        with self.assertRaises(ValueError):
            quality.reuse_identical({**prior,"excluded_nonuniform_groups":[{"left":0,"right":2}]},identity,[row],{"encoding":"srgb"},groups,[])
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
