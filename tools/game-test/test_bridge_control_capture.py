"""Inert reference-collector checks, using synthetic evidence in the project tmp tree."""
from datetime import datetime, timezone
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import bridge_control_capture as collector
import carrier_guard
import desktop
import hdr_region
import runner
from static_capture import read

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class BridgeControlCaptureTests(unittest.TestCase):
    def setUp(self):
        self.run = Path(self.enterContext(project_temporary_directory()))
        self.owner = dict(pid=92, hwnd=172, created=78000, path=str(self.run / "demo.exe"))
        self.policy = dict(mode="native", api="dx10", game_sha256="synthetic")
        self.target = dict(game="just-cause-2", executable=self.owner["path"], bridge_control=self.policy,
                           capture_script=collector.__file__, capture_script_sha256=runner.sha(collector.__file__),
                           capture_hold_seconds=65, hdr_region=dict(reader="mock"))
        self.ready = dict(identity=self.owner, pid=self.owner["pid"], automatic_foreground=True, time=runner.stamp())
        runner.dump(self.run / "owned-process.json", self.owner)
        runner.dump(self.run / "capture-ready.json", self.ready)
        self.seal()
        self.elapsed = 0
        self.enterContext(patch.object(collector, "time", SimpleNamespace(
            monotonic=lambda: self.elapsed, sleep=self.advance)))
        self.enterContext(patch.object(runner.output_lifecycle, "require_open_game_capture", return_value=self.run))
        self.foreground = self.enterContext(patch.object(desktop, "require_foreground"))
        self.enterContext(patch.object(desktop, "client_screen_rect", return_value=(-3840, 0, 0, 2160)))
        self.modules = self.enterContext(patch.object(carrier_guard, "verify_control", side_effect=self.verify))
        self.capture = self.enterContext(patch.object(hdr_region, "capture", side_effect=self.image))

    def advance(self, seconds):
        self.elapsed += seconds

    def seal(self):
        runner.dump(self.run / "target.json", self.target)
        runner.dump(self.run / "source-manifest.json", dict(target_sha256=runner.sha(self.run / "target.json")))
        runner.dump(self.run / "control-modules.json", dict(source=self.owner, mode=self.policy["mode"],
                    game_sha256=self.policy["game_sha256"], unexpected=[]))

    def verify(self, target, owner, directory):
        self.assertEqual(owner, self.owner)
        self.assertEqual(directory, self.run / "control-capture")
        self.advance(3)
        return target["bridge_control"]["mode"] + "_graphics_modules_confirmed"

    def image(self, run, window, settings, *, label, roi):
        self.assertEqual(roi, (0, 0, 3840, 2160))
        self.assertEqual(settings, self.target["hdr_region"])
        self.assertEqual(window, self.owner)
        path = run / runner.output_lifecycle.CAPTURE_REVIEW / (label + ".png")
        path.parent.mkdir()
        path.write_bytes(b"synthetic image")
        receipt = dict(**self.owner, output_pid=window["pid"], output_created=window["created"],
                       output_hwnd=window["hwnd"], width=3840, height=2160, uniform=False, sha256=runner.sha(path),
                       evidence="mock", desktop_qpc=300, frequency=1000)
        runner.dump(path.with_suffix(".json"), receipt)
        return receipt

    def verify_success(self):
        before = runner.sha(self.run / "control-modules.json")
        collector.capture(self.run)
        self.assertEqual(before, runner.sha(self.run / "control-modules.json"))
        self.assertTrue(runner.capture_complete(self.run, self.owner["pid"]))
        self.assertFalse((self.run / "capture-script-result.json").exists())
        self.assertEqual(read(self.run / "control-capture/capture.json")["mode"], self.policy["mode"])
        self.modules.assert_called_once()
        self.capture.assert_called_once()
        self.assertTrue(11 < self.elapsed <= 13)

    def test_native(self):
        self.verify_success()

    def test_reshade_only(self):
        self.policy.update(mode="reshade-only", source_host=str(self.run / "dxgi.dll"), host_sha256="mock")
        self.seal()
        self.verify_success()

    def test_no_control_receipt_for_bridge_or_changed_target(self):
        self.target["carrier"] = dict(enabled=True)
        self.seal()
        with self.assertRaisesRegex(ValueError, "control"):
            collector.capture(self.run)
        self.target.pop("carrier")
        runner.dump(self.run / "target.json", self.target)
        with self.assertRaisesRegex(RuntimeError, "hash"):
            collector.capture(self.run)
        self.capture.assert_not_called()

    def test_foreground_loss_abort_and_deadline(self):
        self.foreground.side_effect = RuntimeError("lost foreground")
        with self.assertRaisesRegex(RuntimeError, "foreground"):
            collector.capture(self.run)
        self.foreground.side_effect = None
        self.ready["time"] = datetime(2021, 1, 1, tzinfo=timezone.utc).isoformat()
        runner.dump(self.run / "capture-ready.json", self.ready)
        with self.assertRaisesRegex(RuntimeError, "budget"):
            collector.capture(self.run)
        self.capture.assert_not_called()

    def test_cancelled_or_replayed_run_cannot_publish(self):
        for name in ("capture-cancel.json", "capture-failed.json", "capture-complete.json"):
            path = self.run / name
            path.write_bytes(b"pre-existing")
            with self.assertRaisesRegex(RuntimeError, "no longer active"):
                collector.capture(self.run)
            self.assertEqual(path.read_bytes(), b"pre-existing")
            path.unlink()
        self.modules.assert_not_called()

    def test_rejects_changed_image(self):
        def corrupt(*args, **kwargs):
            receipt = self.image(*args, **kwargs)
            (self.run / runner.output_lifecycle.CAPTURE_REVIEW / "control-client.png").write_bytes(b"changed")
            return receipt
        self.capture.side_effect = corrupt
        with self.assertRaisesRegex(RuntimeError, "image"):
            collector.capture(self.run)
        self.assertFalse((self.run / "capture-complete.json").exists())

    def test_changed_modules_stop_before_capture(self):
        self.modules.side_effect = RuntimeError("unexpected module")
        with self.assertRaisesRegex(RuntimeError, "unexpected"):
            collector.capture(self.run)
        self.capture.assert_not_called()
        self.assertFalse((self.run / "capture-complete.json").exists())
