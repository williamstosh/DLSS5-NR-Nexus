"""Offline color and protected-output tests. No DDA, HWND or game calls."""
from contextlib import ExitStack
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from PIL import Image
import hdr_region as hr

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from offline import output_lifecycle
from project_temp import project_temporary_directory


def _render(raw, fmt, color, width=1, white=203.):
    png, details = hr._preview(raw, width, 1, dict(format=fmt, output_color=color, sdr_white_nits=white))
    with Image.open(io.BytesIO(png)) as image:
        assert image.info["srgb"] == 0
        return [image.getpixel((x, 0)) for x in range(width)], details


class PreviewTests(unittest.TestCase):
    def test_sdr_channels_and_10bit_alpha(self):
        self.assertEqual(_render(bytes([71, 45, 9, 27]), 87, 0)[0], [(9, 45, 71)])
        self.assertEqual(_render(bytes([71, 45, 9, 27]), 28, 0)[0], [(71, 45, 9)])
        self.assertEqual(_render(struct.pack("<I", 1023 + (512 << 10) + (2 << 30)), 24, 0)[0], [(255, 128, 0)])
        self.assertEqual(_render(struct.pack("<4e", .5, 0, 1, 1), 10, 0)[0], [(188, 0, 255)])
        self.assertEqual(_render(bytes([255] * 4), 87, 0)[1]["white_fraction"], 1.)

    def test_hdr_shoulder_and_pq_decoding(self):
        linear = b"".join(struct.pack("<4e", *([level / 80.] * 3), 1.) for level in (0., 80., 203., 400., 1000.))
        codes = b"".join(struct.pack("<I", (0x100401 * level) | 0xc0000000) for level in (0, 497, 594, 668, 769))
        rgb, meta = _render(linear, 10, 12, 5)
        pq, proof = _render(codes, 24, 12, 5)
        self.assertEqual(meta["max_pre_map_channel_nits"], 1000.)
        self.assertAlmostEqual(proof["max_pre_map_channel_nits"], 1000., delta=5.)
        self.assertEqual(meta["white_fraction"], 0.)
        self.assertGreater(rgb[-1][0], rgb[-2][0])
        self.assertGreater(rgb[-2][0], rgb[-3][0])
        self.assertEqual(rgb[0], (0, 0, 0))
        for reference, actual in zip(rgb, pq):
            self.assertLessEqual(max(abs(a-b) for a, b in zip(reference, actual)), 1)
        signed = struct.pack("<4e", -1, .25, 3., 0.)
        pixels, meta = _render(signed, 10, 1, white=0)
        self.assertTrue(meta["reference_fallback"])
        self.assertEqual(meta["negative_channels"], 1)
        self.assertEqual(pixels[0][0], 0)

    def test_reject_ambiguous_and_nonfinite_data(self):
        for fmt, color in ((24, 1), (87, 12), (28, 12), (10, 99)):
            with self.assertRaises(ValueError):
                _render(bytes(4), fmt, color)
        for value in (float("inf"), float("nan")):
            with self.assertRaises(ValueError):
                _render(struct.pack("<4e", value, 0, 0, 1), 10, 12)

    def test_client_coordinates(self):
        bounds = (-1920, -240, 0, 840)
        self.assertEqual(hr._region(bounds, None), (-1680, -105, -240, 705))
        self.assertEqual(hr._region(bounds, (0, 0, 1920, 1080)), bounds)
        for roi in ((-1, 0, 20, 20), (0, 0, 1921, 10), (0, 1079, 1, 2), (0, 0, 1, 0), (True, 0, 1, 2)):
            with self.assertRaises(ValueError):
                hr._region(bounds, roi)


class ProtectedTests(unittest.TestCase):
    def setUp(self):
        stack = self.enterContext(ExitStack())
        tmp = Path(stack.enter_context(project_temporary_directory()))
        self.run = output_lifecycle.open_game_capture(ROOT, tmp / "game")
        self.review = self.run / output_lifecycle.CAPTURE_REVIEW
        self.source = dict(pid=202, created=1234567, hwnd=33, path=str(tmp / "game.exe"))
        self.child = dict(pid=303, created=2345678, source_hwnd=33, source_pid=202,
                          generation=8, path=str(tmp / "carrier.exe"))
        self.settings = dict(root=str(ROOT), sha256="dll", module_sha256="py", dll="unopened")
        self.desktop = SimpleNamespace(require_foreground=Mock(), client_screen_rect=Mock(return_value=(-20, 42, 300, 222)))
        stack.enter_context(patch.dict(sys.modules, desktop=self.desktop,
                                       runner=SimpleNamespace(output_lifecycle=output_lifecycle)))
        stack.enter_context(patch.object(hr, "prepare", return_value=self.settings))
        self.native = stack.enter_context(patch.object(hr, "_read_region", return_value=(
            bytes([5, 99, 200, 255] * 16), dict(format=87, output_color=0, sdr_white_nits=0))))
        self.find = stack.enter_context(patch.object(hr, "_output_window", return_value=45))
        self.write("owned-process.json", self.source)
        self.policy()

    def write(self, name, data):
        (self.run / name).write_text(json.dumps(data), encoding="utf-8")

    def policy(self, bridge=False):
        target = dict(executable=self.source["path"], hdr_region=self.settings)
        if bridge:
            hashes = {self.child["path"]: "accepted"}
            target["carrier"] = dict(executable=self.child["path"], hashes=hashes)
            self.write("carrier-process.json", dict(source=self.source, carrier=self.child, carrier_modules=hashes))
        self.write("target.json", target)
        self.write("source-manifest.json", dict(target_sha256=hr._digest(self.run / "target.json"),
                  files=[dict(name="hdr_region.py", sha256="py")]))

    def capture(self, **kwargs):
        return hr.capture(self.run, self.source, self.settings, label="sample", roi=(1, 1, 4, 4), **kwargs)

    def test_saved_area_and_review_lifecycle(self):
        result = self.capture()
        self.assertEqual((result["pid"], result["output_hwnd"]), (202, 33))
        self.assertEqual(self.native.call_args.args[-1], (-19, 43, -15, 47))
        self.assertFalse(result["visual_acceptance"])
        self.assertEqual(result["sha256"], hashlib.sha256((self.review / "sample.png").read_bytes()).hexdigest())
        self.assertEqual(result, hr._read(self.review / "sample.json"))
        with self.assertRaises(FileExistsError):
            self.capture()
        self.assertTrue(output_lifecycle.finish_game_capture(self.run, "Passed", collectors_stopped=True,
                        game_exited=True, originals_restored=True))
        with self.assertRaises(RuntimeError):
            self.capture()
        self.assertEqual(self.native.call_count, 1)

    def test_lost_foreground_or_occlusion_writes_nothing(self):
        self.desktop.require_foreground.side_effect = [None, RuntimeError("lost")]
        with self.assertRaisesRegex(RuntimeError, "lost"):
            self.capture()
        self.desktop.require_foreground.side_effect = None
        self.native.side_effect = RuntimeError("occluded")
        with self.assertRaisesRegex(RuntimeError, "occluded"):
            self.capture()
        self.assertFalse(self.review.exists())

    def test_client_moves_or_window_identity_changes(self):
        self.desktop.client_screen_rect.side_effect = [(-20, 42, 300, 222), (-20, 43, 300, 223)]
        with self.assertRaises(RuntimeError):
            self.capture()
        for key in ("pid", "created", "hwnd", "path"):
            self.write("owned-process.json", self.source | {key: 777})
            with self.assertRaises(RuntimeError):
                self.capture()
        self.assertEqual(self.native.call_count, 1)
        self.assertFalse(self.review.exists())

    def test_cancellation_and_unsafe_paths(self):
        with self.assertRaises(ValueError):
            hr.capture(self.run, self.source, self.settings, label="../outside")
        self.write("capture-cancel.json", {})
        with self.assertRaises(RuntimeError):
            self.capture()
        self.native.assert_not_called()
        self.assertFalse(self.review.exists())

    def test_carrier_required_and_bound(self):
        self.policy(True)
        with self.assertRaises(RuntimeError):
            self.capture()
        with self.assertRaises(RuntimeError):
            self.capture(carrier=self.child | dict(generation=9))
        self.native.assert_not_called()
        result = self.capture(carrier=self.child)
        self.assertEqual((result["output_pid"], result["output_created"], result["output_hwnd"]), (303, 2345678, 45))

    def test_changed_carrier_or_target(self):
        self.policy(True)
        self.find.side_effect = [45, 46]
        with self.assertRaisesRegex(RuntimeError, "changed"):
            self.capture(carrier=self.child)
        self.write("target.json", {})
        with self.assertRaises(RuntimeError):
            self.capture(carrier=self.child)
        self.assertEqual(self.native.call_count, 1)
        self.assertFalse(self.review.exists())


if __name__ == "__main__":
    unittest.main()
