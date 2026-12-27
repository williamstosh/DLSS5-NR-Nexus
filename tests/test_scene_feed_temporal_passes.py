"""Synthetic D3D11 metadata and captured-range checks. No game or GPU is required."""

import json
import math
from pathlib import Path
from struct import pack_into
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/scene-feed"))
from scene_feed import load_frames
from temporal_passes import assess_temporal_passes


class TemporalPasses(unittest.TestCase):
    def setUp(self):
        base = ROOT / "tmp/scene-feed/sr"
        base.mkdir(parents=True, exist_ok=True)
        output = tempfile.TemporaryDirectory(dir=base)
        self.addCleanup(output.cleanup)
        self.directory = Path(output.name)
        self.rows = []
        for index in (1, 2):
            slots = [(2, 1), (26, 2), (21, 3), (11, 4), (22, 3), (10, 5 + index % 2)]
            inputs = [dict(binding=f"cs.srv.{slot}", id=identity, format=fmt, mip=0,
                           width=w, height=h) for slot, ((fmt, identity), (w, h)) in enumerate(zip(
                               slots, [(1, 1), *[(48, 32)] * 4, (80, 50)]))]
            out = dict(binding="cs.uav.0", id=6 - index % 2, format=10, width=80, height=50, mip=0)
            globals_cb = bytearray(4096)
            view = bytearray(8192)
            pack_into("<f", globals_cb, 0, 1 if index == 1 else .5)
            pack_into("<2f", globals_cb, 28 * 16, (-1) ** index * .25, .25)
            for data, reg, width, height in ((globals_cb, 19, 48, 32), (globals_cb, 23, 80, 50),
                                              (view, 130, 40, 25)):
                pack_into("<4f", data, reg * 16, width, height, 1 / width, 1 / height)
            pack_into("<4f", globals_cb, 24 * 16, 0, 0, 80, 50)
            for offset in (0, 5, 10, 15):
                pack_into("<f", view, 122 * 16 + 4 * offset, 1)
            for register in (30, 126):
                pack_into("<2f", view, register * 16, (-1) ** index * .5 / 40, -.5 / 25)
            pack_into("<2f", view, 126 * 16 + 8, -(-1) ** index * .5 / 40, -.5 / 25)
            pack_into("<2f", view, 135 * 16 + 4, 1 / index, index)
            buffers = []
            for slot, buf in enumerate((globals_cb, view)):
                name = f"{index}-{slot}.cb"
                (self.directory / name).write_bytes(buf)
                buffers.append(dict(slot=slot, offset=256, size=len(buf), file=name))
            self.rows.append(dict(frame=index, stage="cs", shader="0x12345678", groups=[10, 7, 1],
                                  threads=[8, 8, 1], bindings_complete=True, inputs=inputs,
                                  outputs=[out], constant_buffers=buffers))

    def analyze(self):
        (self.directory / "manifest.json").write_text(json.dumps(dict(
            schema="scene-feed/1", session="synthetic", stream=12, api="d3d11", frames=self.rows)))
        result = assess_temporal_passes(load_frames(self.directory))
        self.assertNotIn(str(self.directory), json.dumps(result, allow_nan=False))
        self.assertTrue(all(r["suppress_original"] is False for r in result))
        return result

    def test_cropped_range_and_active_render_grid(self):
        first, second = self.analyze()
        self.assertEqual(first["status"], "unverified")
        self.assertEqual(second["status"], "read_only_match")
        self.assertFalse(second["view_identified"])
        self.assertEqual(second["rendered_size"], [40, 25])
        self.assertEqual(second["output_size"], [80, 50])
        self.assertTrue(second["lower_resolution"])
        self.assertEqual(second["history_from_frame"], 1)
        self.assertAlmostEqual(second["jitter_px_candidate"][1], .25)

    def test_false_candidates_and_aliases(self):
        last = self.rows[-1]
        last["inputs"][3].update(width=1, height=1)
        self.assertIn("placeholder_motion", self.analyze()[-1]["reasons"])
        last["inputs"][3].update(width=48, height=32)
        last["outputs"].append(dict(last["outputs"][0], binding="cs.uav.1"))
        self.assertIn("auxiliary_or_unexpected_output", self.analyze()[-1]["reasons"])
        last["outputs"].pop()
        last["inputs"][1]["id"] = last["outputs"][0]["id"]
        self.assertEqual(self.analyze()[-1]["status"], "incompatible")

    def test_active_target_with_padded_history(self):
        for frame in self.rows:
            frame["outputs"][0]["height"] = frame["inputs"][5]["height"] = 56
            frame["inputs"][1]["format"] = 10
            frame["inputs"][3]["format"] = 35
        row = self.analyze()[-1]
        self.assertEqual(row["status"], "read_only_match")
        self.assertEqual(row["output_size"], [80, 50])
        self.assertEqual(row["output_allocation"], [80, 56])
        self.rows[1]["outputs"][0]["height"] = self.rows[1]["inputs"][5]["height"] = 49
        self.assertEqual(self.analyze()[-1]["status"], "incompatible")

    def test_ambiguous_and_discontinuous_history(self):
        last = self.rows[-1]
        for patch in (dict(frame=4), dict(reset=True), dict(stream=8), dict(view=4),
                      dict(shader="0x12345679"), dict(bindings_complete=False)):
            with self.subTest(patch=patch):
                self.rows[-1] = dict(last, **patch)
                self.assertTrue(all(r["status"] == "unverified" for r in self.analyze()))
        self.rows[-1] = last
        self.rows.insert(0, self.rows[0])
        self.assertTrue(all("ambiguous_dispatch" in r["reasons"] for r in self.analyze()))
        self.rows.pop(0)
        last["inputs"][5]["id"] = 91
        self.assertIn("previous_output_not_bound_as_history", self.analyze()[-1]["reasons"])

    def test_invalid_or_missing_constants(self):
        path = self.directory / "2-1.cb"
        data = bytearray(path.read_bytes())
        pack_into("<f", data, 126 * 16, float("nan"))
        path.write_bytes(data)
        self.assertIn("inconsistent_projection_jitter", self.analyze()[-1]["reasons"])
        path.write_bytes(data[:-1])
        self.assertIn("missing_or_incomplete_constants", self.analyze()[-1]["reasons"])

    def native_filter(self, coefficient=2.29, phase_sign=1):
        for index, row in enumerate(self.rows, 1):
            row["groups"] = [6, 4, 1]
            row["inputs"][1]["format"] = 10
            for slot in (row["inputs"][5], row["outputs"][0]):
                slot.update(width=48, height=32)
            paths = [self.directory / cb["file"] for cb in row["constant_buffers"]]
            globals_cb, view = [bytearray(p.read_bytes()) for p in paths]
            for data, reg in ((globals_cb, 21), (globals_cb, 23), (globals_cb, 28), (view, 130), (view, 132)):
                pack_into("<4f", data, reg * 16, 48, 32, 1 / 48, 1 / 32)
            pack_into("<4I", globals_cb, 20 * 16, 0, 0, 47, 31)
            pack_into("<4f", globals_cb, 24 * 16, 0, 0, 48, 32)
            dx, dy = (-1)**index * .25, .125
            for reg in (30, 126):
                pack_into("<2f", view, reg * 16, dx / 24, -dy / 16)
            pack_into("<2f", view, 126 * 16 + 8, -dx / 24, -dy / 16)
            taps = [(0, -1), (-1, 0), (0, 0), (1, 0), (0, 1)]
            weights = [math.exp(-coefficient * ((x - phase_sign * dx)**2 + (y - dy)**2)) for x, y in taps]
            for reg, weight in enumerate(weights, 10):
                pack_into("<f", globals_cb, reg * 16, weight / sum(weights))
            paths[0].write_bytes(globals_cb)
            paths[1].write_bytes(view)

    def test_native_filter_phase_and_reject_other_kernels(self):
        self.native_filter()
        first, second = self.analyze()
        self.assertEqual(second["status"], "read_only_match")
        self.assertEqual(second["profile"], "ue4-sm5-native-gaussian5/1")
        self.assertAlmostEqual(second["filter_phase_px"][0], .25, places=6)
        self.assertAlmostEqual(second["filter_phase_px"][1], .125, places=6)
        self.native_filter(coefficient=2.0)
        self.assertIn("different_filter_kernel", self.analyze()[-1]["reasons"])
        self.native_filter(phase_sign=-1)
        self.assertIn("inconsistent_projection_jitter", self.analyze()[-1]["reasons"])

    def test_native_filter_rejects_forged_weights_and_view(self):
        for slot, reg, fmt, value, reason in (
                (0, 10, "f", float("nan"), "invalid_filter_weights"),
                (0, 12, "f", .125, "invalid_filter_weights"),
                (0, 20, "I", 1, "different_native_filter_layout"),
                (1, 132, "f", 47, "different_native_filter_layout"),
                (1, 30, "f", .02, "inconsistent_projection_jitter")):
            with self.subTest(slot=slot, reg=reg):
                self.native_filter()
                path = self.directory / f"2-{slot}.cb"
                data = bytearray(path.read_bytes())
                pack_into("<" + fmt, data, reg * 16, value)
                path.write_bytes(data)
                self.assertIn(reason, self.analyze()[-1]["reasons"])

    def test_reused_history_with_different_phase_or_exposure(self):
        path = self.directory / "2-0.cb"
        globals_cb = bytearray(path.read_bytes())
        pack_into("<f", globals_cb, 0, 1)
        path.write_bytes(globals_cb)
        self.assertIn("history_exposure_mismatch", self.analyze()[-1]["reasons"])
        path = self.directory / "2-1.cb"
        view = bytearray(path.read_bytes())
        pack_into("<f", view, 126 * 16 + 8, 0)
        path.write_bytes(view)
        self.assertIn("previous_jitter_mismatch", self.analyze()[-1]["reasons"])

    def test_missing_bindings_and_unrelated_api(self):
        self.rows[0]["api"] = "d3d12"
        self.rows[1].pop("inputs")
        row, = self.analyze()
        self.assertEqual(row["status"], "unverified")


if __name__ == "__main__":
    unittest.main()
