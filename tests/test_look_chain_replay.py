import hashlib
import json
import sys
import tempfile
from pathlib import Path
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "offline"))
from look_chain_replay import ARMS, ContractError, bilinear, color, light_metrics, previous_points, reduce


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


    def reduce_receipt(self, dxgi, encoding, raw, result_unit=None, frame_unit=lambda _: None):
        # Match the actual directory/hashed Meta/raw ABI, without launching GPU/NGX.
        digest = lambda data: hashlib.sha256(data).hexdigest()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            capture, run = root / "capture", root / "run"
            capture.mkdir()
            run.mkdir()
            report = {"schema": "nr-nexus-look-chain-replay-result/1", "timing": False,
                      "width": 2, "height": 1, "color_dxgi": dxgi, "hdr_mode": encoding,
                      "runtime_sha256": "fixture", "source_frames": [], "arms": []}
            if result_unit is not None:
                report["source_unit_nits"] = result_unit
            for i in range(24):
                source = {"source": 1, "generation": 1, "sequence": i+1, "source_ns": (i+1)*16_000_000,
                          "recording": 1, "recording_generation": i+1, "plane_sha256": [digest(raw)]}
                fields = {"schema": "nr-nexus-upscaled-replay-v1", "index": i, "frames_requested": 24,
                          "complete": 1, "source": 1, "source_generation": 1, "sequence": i+1,
                          "source_ns": source["source_ns"], "recording": 1, "recording_generation": i+1,
                          "output": 2, "output_epoch": 1, "encoding": encoding,
                          "S": f"frame-{i}.S.raw", "S.width": 2, "S.height": 1, "S.dxgi": dxgi}
                unit = frame_unit(i)
                if unit is not None:
                    fields["source_unit_nits"] = unit
                meta = "".join(f"{k}={v}\n" for k, v in fields.items()).encode()
                (capture / f"frame-{i}.meta").write_bytes(meta)
                (capture / fields["S"]).write_bytes(raw)
                source["meta_sha256"] = digest(meta)
                report["source_frames"].append(source)
            for name, (mode, chain_exit) in ARMS.items():
                raw_path = run / f"{name}.raw"
                output = raw
                if (encoding, dxgi) == (1, 10) and mode:
                    output = np.frombuffer(raw, dtype="<f2").copy().reshape(2, 4)
                    output[1, :3] += (mode / 4)
                    output = output.tobytes()
                raw_path.write_bytes(output)
                report["arms"].append({"name": name, "mode": mode, "chain_exit": chain_exit, "frames": [
                    {"frame": i, "source_sequence": src["sequence"], "source_ns": src["source_ns"],
                     "ngx_accepted": 2, "gpu_completed": True, "file": raw_path.name, "sha256": digest(output)}
                    for i, src in enumerate(report["source_frames"])]})
            (run / "result.json").write_text(json.dumps(report), encoding="utf-8")
            return reduce(capture, run, {"edges": {"0": [[0, 0, 1, 1], [1, 0, 1, 1]]}})

    def test_fp16_keeps_native_relative_linear_values_in_both_modes(self):
        raw = np.array([-.5, -.5, -.5, .25, 1.5, 1.5, 1.5, .125], dtype="<f2").tobytes()
        relative = self.reduce_receipt(10, 1, raw, 0, lambda _: 0)
        self.assertIn("no absolute nit scale", relative["units"])
        self.assertIsNone(relative["unit_contract"]["luma_nits_per_report_unit"])
        edges = relative["frames"][0]["edges"]
        self.assertAlmostEqual(edges["original"], 2)
        for name in ("ordinary-a", "ordinary-b", "plus-a", "plus-b"):
            self.assertAlmostEqual(edges[name], 2 + ARMS[name][0] / 4)
        scaled = self.reduce_receipt(10, 1, raw, 37.25, lambda _: 37.25)
        self.assertEqual(scaled["unit_contract"]["luma_nits_per_report_unit"], 37.25)
        self.assertEqual(scaled["unit_contract"]["luma_weights"], [.2126, .7152, .0722])
        self.assertEqual(scaled["frames"], relative["frames"])
        for supplied, frame_unit in ((80, lambda i: 80 if i < 23 else 81),
                                     (0, lambda _: None), (None, lambda _: 0),
                                     (-1, lambda _: -1), (80, lambda i: "NaN" if i else 80)):
            with self.subTest(result=supplied, frame=frame_unit(23)):
                with self.assertRaisesRegex(ContractError, "source_unit_nits"):
                    self.reduce_receipt(10, 1, raw, supplied, frame_unit)

    def test_old_sdr_and_pq_receipts_need_no_fp16_scale(self):
        raw = np.array([0, 512 | 512 << 10 | 512 << 20], dtype="<u4").tobytes()
        sdr, pq = (self.reduce_receipt(24, encoding, raw) for encoding in (0, 2))
        self.assertIsNone(sdr["unit_contract"]["luma_nits_per_report_unit"])
        self.assertEqual(pq["unit_contract"]["luma_nits_per_report_unit"], 80)
        self.assertAlmostEqual(sdr["frames"][0]["edges"]["original"], .2145, places=3)
        self.assertGreater(pq["frames"][0]["edges"]["original"], 1)

if __name__ == "__main__":
    unittest.main()