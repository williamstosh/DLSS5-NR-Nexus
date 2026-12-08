import sys
from pathlib import Path
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "offline"))
from look_chain_replay import bilinear, color, light_metrics, previous_points


class LookChainReductionTests(unittest.TestCase):
    def test_light_uses_common_raw_onset_and_signed_spatial_step(self):
        times = np.array([0, 10, 20, 33, 48, 64, 83, 100]) * 1_000_000
        original = np.array([.6, .6, .4, .4, .4, .4, .4, .4])
        spatial = np.array([.8, .8, .4, .4, .4, .4, .4, .4])
        delayed = np.array([.8, .8, .8, .59, .42, .36, .4, .4])
        data = {"original": original, "spatial-off": spatial, "ordinary-b": delayed}
        roi = {"pre": [0, 1], "post": [6, 7], "kind": "step"}
        result = light_metrics(times, data, roi)
        self.assertEqual(result["source_start_frame"], 2)
        arm = result["arms"]["ordinary-b"]
        self.assertEqual(arm["t50"], {"frames": 1, "ms": 13})
        self.assertEqual(arm["t90"], {"frames": 2, "ms": 28})
        self.assertAlmostEqual(arm["overshoot_fraction"], .10)
        self.assertEqual(arm["post_steady_rms"], 0)
        roi["kind"] = "non-step"
        result = light_metrics(times, data, roi)
        self.assertNotIn("t90", result["arms"]["ordinary-b"])
        self.assertGreater(result["arms"]["ordinary-b"]["response_error_vs_spatial"]["rmse"], 0)

    def test_shifted_guide_rect_signed_scale_and_jitter(self):
        motion = np.full((3, 4, 2), np.nan, dtype=np.float32)
        motion[1, 2] = [0.75, 0]
        fields = {"motion_rect": "1,1,2,1", "has_jitter": "1", "jitter_x": "0.5",
                  "jitter_y": "0", "input_width": "2", "input_height": "1",
                  "motion_scale_x": "-1", "motion_scale_y": "1", "create_flags": "4"}
        previous = {**fields, "jitter_x": "0"}
        px, py, valid = previous_points(fields, previous, motion, [1, 0, 1, 1], 4, 1)
        self.assertTrue(valid[0, 0])
        self.assertEqual(px[0, 0], .5)
        image = np.arange(4).reshape(1, 4, 1)
        self.assertEqual(bilinear(image, px, py)[0, 0, 0], .5)
        _, _, invalid = previous_points(fields, previous, motion, [0, 0, 1, 1], 4, 1)
        self.assertFalse(invalid[0, 0])

    def test_sdr_and_pq_decodes_are_different(self):
        packed = np.array([512 | 512 << 10 | 512 << 20], dtype="<u4").tobytes()
        self.assertAlmostEqual(color(packed, 1, 1, 24, 0)[0, 0, 0], .2145, places=3)
        # Nominal PQ half-code is ~92 nits, >1 in units of 80 nits.
        self.assertGreater(color(packed, 1, 1, 24, 2)[0, 0, 0], 1)


if __name__ == "__main__":
    unittest.main()