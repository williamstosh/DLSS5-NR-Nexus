"""CPU checks with a moving stripe, revealed background and independent motion labels."""

import json
from pathlib import Path
from types import SimpleNamespace
import sys
import tempfile
import unittest
from unittest.mock import patch

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/scene-feed"))
import motion_ab as ab
from scene_feed import REPLAY, SCHEMA, load_frames


class MotionTest(unittest.TestCase):
    def setUp(self):
        directory = ROOT / "tmp/scene-feed/motion"
        directory.mkdir(exist_ok=True, parents=True)
        self.temp = tempfile.TemporaryDirectory(dir=directory)
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.args = SimpleNamespace(estimator="captured", step=1, midpoint=False)
        rows = []
        for i in range(5):
            seq = 100 + i
            stripe = np.zeros((16, 32), np.uint8)
            stripe[:, 8+2*i] = 255
            color = np.repeat(stripe[..., None], 4, axis=2)
            depth = np.where(stripe, .75, .2).astype("<f4")
            native = np.zeros((16, 32, 2), "<f4")
            native[stripe > 0, 0] = -2
            estimate = native.copy()
            estimate[7, 8+2*i] = 0
            reveal = np.roll(stripe, -2, axis=1)
            layers = []
            for role, kind, data, fmt in (("upscaled", "color", color, 28),
                                         ("reference-depth", "depth", depth, 41),
                                         ("native-motion", "motion", native, 16),
                                         ("estimated-motion", "motion", estimate, 16),
                                         ("dynamic-mask", "mask", stripe, 61),
                                         ("disocclusion-mask", "mask", reveal, 61),
                                         ("confidence", "confidence", np.full_like(stripe, 255), 61)):
                path = self.root / f"{seq}-{role}.bin"
                data.tofile(path)
                item = dict(frame=seq, role=role, kind=kind, file=path.name, width=32, height=16, format=fmt)
                if kind == "depth":
                    item["reversed"] = True
                if kind in ("motion", "confidence"):
                    item.update(previous_frame=seq-1, jittered=False, motion_scale=[1, 1])
                layers.append(item)
            rows.append(dict(frame=seq, source_ns=(i+1)*10_000_000, reset=i == 0, encoding=0,
                             color=layers[0], candidates=layers[1:]))
        doc = dict(schema=SCHEMA, session="test", api="fixture", stream="s", view="v", frames=rows)
        (self.root / "manifest.json").write_text(json.dumps(doc), encoding="utf-8")
        self.frames = load_frames(self.root)

    def test_independent_regions_and_native_cross_check(self):
        report = ab.analyze(self.frames, self.args)
        self.assertEqual(len(report["pairs"]), 4)
        result = report["summary"]
        self.assertEqual(result["changed"], 4)
        groups = result["groups"]
        for name in ("dynamic-mask", "thin", "edge", "native_consistent"):
            self.assertEqual(groups[name]["changed"], 4)
        self.assertEqual(groups["disocclusion-mask"]["changed"], 0)
        self.assertEqual(groups["possible_reveal"]["count"], 4*16)
        self.assertEqual(groups["native_unverified"]["count"], 4*16)
        self.assertEqual(groups["edited"]["native_distance_px"]["a"], 2.)
        self.assertEqual(groups["edited"]["native_distance_px"]["b"], 0.)
        self.assertEqual(groups["edited"]["warp_rgb_mae"]["b"], 0.)
        self.assertNotIn(str(self.root), json.dumps(report, allow_nan=False))

    def test_wrong_previous_depth_prevents_repair(self):
        # The neighbor would match color exactly, but the old surface no longer agrees.
        depth = ab.texture(self.frames[0], "reference-depth")
        changed = np.fromfile(depth["file"], "<f4").reshape(16, 32)
        changed[7, 8] = .3
        changed.tofile(depth["file"])
        report = ab.analyze(self.frames[:2], self.args)
        self.assertEqual(report["summary"]["changed"], 0)

    def test_same_color_far_alias_is_not_a_local_repair(self):
        # A repeated stripe 10 pixels away supplies the same color and depth as the correct motion.
        prior, current = (ab.planes(frame) for frame in self.frames[:2])
        for layer in prior:
            layer[:, 20] = layer[:, 8]
        motion = np.zeros((16, 32, 2), np.float32)
        motion[:, 10, 0] = 10
        motion[7, 10, 0] = 0
        result = ab.compare(prior, current, motion, np.ones((16, 32)), 1)
        self.assertEqual(result["changed"], 0)

    def test_mismatched_metadata_and_missing_guide_rejected(self):
        for key, value in (("frame", 123), ("previous_frame", 99), ("jittered", None),
                           ("motion_scale", [1, 0]), ("motion_scale", [1, float("inf")])):
            with self.subTest(key=key), patch.dict(ab.texture(self.frames[1], "estimated-motion"), {key: value}):
                with self.assertRaises(ValueError):
                    ab.analyze(self.frames[:2], self.args)
        for key, value in (("source_ns", 1), ("stream", "another"), ("frame", 102), ("color", None)):
            with self.subTest(key=key), patch.dict(self.frames[1], {key: value}):
                with self.assertRaises(ValueError):
                    ab.analyze(self.frames[:2], self.args)
        with patch.dict(ab.texture(self.frames[1], "reference-depth"), {"role": "unclassified"}):
            with self.assertRaises(ValueError):
                ab.analyze(self.frames[:2], self.args)

    def test_reset_never_reuses_unrelated_prior(self):
        self.frames[2]["reset"] = True
        report = ab.analyze(self.frames, self.args)
        self.assertEqual([r["frame"] for r in report["pairs"]], [101, 103, 104])

    def test_camera_projection_requires_matching_timing_and_observed_depth(self):
        frame = self.frames[1]
        matrix = np.eye(4)
        matrix[3, 0] = -4 / 32
        frame["camera"] = dict(convention="d3d-row-vector-unjittered-reversed-z",
                               previous_frame=100, clip_to_previous_clip=matrix.tolist())
        groups = ab.analyze(self.frames[:2], self.args)["summary"]["groups"]
        self.assertEqual(groups["camera_native_agree"]["count"], 16)
        self.assertGreater(groups["camera_native_diverge"]["count"], 200)
        self.assertEqual(groups["edited"]["camera_distance_px"]["b"], 0.)
        matrix[3, 2] = .1
        frame["camera"]["clip_to_previous_clip"] = matrix.tolist()
        groups = ab.analyze(self.frames[:2], self.args)["summary"]["groups"]
        self.assertEqual(groups["camera_depth_consistent"]["count"], 0)
        with patch.dict(frame["camera"], previous_frame=99):
            with self.assertRaises(ValueError):
                ab.analyze(self.frames[:2], self.args)
        with patch.dict(frame["camera"], convention="unknown"):
            groups = ab.analyze(self.frames[:2], self.args)["summary"]["groups"]
            self.assertNotIn("camera_depth_consistent", groups)

    def test_crop_and_monotonic_qpc(self):
        for frame in self.frames:
            frame["qpc"] = frame.pop("source_ns") // 100
            frame["qpc_frequency"] = 10_000_000
            for item in [frame["color"], *frame["candidates"]]:
                item.update(source_width=64, source_height=64, x=9, y=24)
        report = ab.analyze(self.frames, self.args)
        self.assertEqual(report["clock"], "qpc")
        self.assertEqual(report["summary"]["changed"], 4)
        self.frames[1]["color"]["x"] = 10
        with self.assertRaises(ValueError):
            ab.analyze(self.frames, self.args)

    def test_jitter_corrected_on_both_axes_and_invalid_motion_untrusted(self):
        old, new = self.frames[:2]
        old["jitter"] = [-.25, .25]
        new.update(schema=REPLAY, jitter=[.25, -.25])
        item = ab.texture(new, "native-motion")
        item.update(jittered=True, motion_scale=[2, 3])
        value = ab.motion(new, old, "native-motion", (16, 32))
        np.testing.assert_allclose(value[0, 10], [-3.5, -.5])
        value[0, 10] = np.nan
        result = ab.compare(ab.planes(old), ab.planes(new), np.zeros_like(value), np.ones((16, 32)), 1, value)
        self.assertGreater(result["groups"]["native_unverified"]["count"], 0)
        old["jitter"] = None
        with self.assertRaises(ValueError):
            ab.motion(new, old, "native-motion", (16, 32))

    def test_held_out_source_not_submitted_or_used_as_native_reference(self):
        self.args.estimator = "nvof"
        self.args.midpoint = True
        seen = []

        def fake(color, depth, reset):
            seen.append(np.argmax(color[0, :, 0]))
            return np.zeros((16, 32, 2), np.float32), np.ones_like(depth)

        with patch.object(ab, "replay") as replay:
            replay.return_value.__enter__.return_value = fake
            report = ab.analyze(self.frames, self.args)
            self.assertEqual(seen, [8, 12, 16])
            self.assertEqual([p["middle_frame"] for p in report["pairs"]], [101, 103])
            self.assertIn("midpoint_rgb_mae", report["summary"]["groups"]["all"])
            self.assertNotIn("native_consistent", report["summary"]["groups"])
            self.frames[1]["source_ns"] += 4_000_000
            report = ab.analyze(self.frames, self.args)
            self.assertEqual([p["middle_frame"] for p in report["pairs"]], [103])
            self.assertEqual(report["skipped"][-1]["reason"], "irregular_cadence")
            self.frames[3]["reset"] = True
            self.assertEqual(ab.analyze(self.frames, self.args)["pairs"], [])
            self.frames[3].pop("source_ns")
            with self.assertRaises(ValueError):
                ab.analyze(self.frames, self.args)


if __name__ == "__main__":
    unittest.main()
