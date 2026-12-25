import sys
import unittest
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"))
import fg_quality_color_pair as pair


class ColorPairTests(unittest.TestCase):
    def test_exact_transfer_roundtrip(self):
        linear = np.random.default_rng(9).uniform(0, 1, (10, 12, 3))
        for encoding in ("srgb", "pq"):
            with self.subTest(encoding=encoding):
                np.testing.assert_allclose(pair.decode(pair.encode(linear, encoding),encoding),
                                           linear, rtol=0, atol=1e-12)

    def test_neutral_white_and_encoding_precision(self):
        white = np.ones((1, 1, 3))
        black = np.zeros((1, 1, 3))
        self.assertAlmostEqual(float(pair.encode(white,"pq").mean()), .5806889, places=5)
        np.testing.assert_allclose(pair.decode(pair.encode(black,"pq"),"pq"), black, atol=1e-12)
        linear = pair.fixture.render(64,32,3,"occlusion")
        for layout,encoding,levels in (("RGBA8","srgb",255),("RGB10A2","pq",1023)):
            code = pair.encode(linear,encoding)
            q = np.floor(code*levels+.5)/levels
            restored = pair.decode(q,encoding)
            self.assertLess(np.sqrt(np.mean((restored-linear)**2)), .005)
            self.assertEqual(pair.fixture.encoded(code, layout).shape[:2], linear.shape[:2])


if __name__ == "__main__":
    unittest.main()
