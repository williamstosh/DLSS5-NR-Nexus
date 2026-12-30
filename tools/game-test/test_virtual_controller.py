import io
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

import virtual_controller as pad

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class VirtualControllerTests(unittest.TestCase):
    def setUp(self):
        fixture = project_temporary_directory()
        self.addCleanup(fixture.cleanup)
        self.owner = dict(pid=71, hwnd=123, path=r"D:\Fixture\Stray.exe", created=224)
        self.controller = pad.BoundController(self.owner, "qualified-helper.exe", Path(fixture.name))
        self.child = Mock(pid=22, stdin=io.StringIO())
        self.child.poll.return_value = 0

    def test_ready_is_ignored_without_same_pid_hwnd_and_session(self):
        rows = [dict(event="before_connect", client_pid=22, target_pid=71, target_hwnd=123,
                     client_session=1, target_session=2),
                dict(event="ready", slot=0, readback_qualified=True)]
        with (patch.object(pad.subprocess, "Popen", return_value=self.child),
              patch.object(self.controller, "rows", return_value=rows),
              patch.object(pad.desktop, "require_foreground")):
            with self.assertRaisesRegex(RuntimeError, "no button sent"):
                self.controller.attach()
        self.assertIsNone(self.controller.slot)
        self.assertEqual(self.child.stdin.getvalue(), "")

    def test_qualified_press_requires_same_slot_and_neutral_readback(self):
        rows = [dict(event="before_connect", client_pid=22, target_pid=71, target_hwnd=123,
                     client_session=1, target_session=1),
                dict(event="ready", slot=3, readback_qualified=True)]
        with (patch.object(pad.subprocess, "Popen", return_value=self.child),
              patch.object(self.controller, "rows", return_value=rows),
              patch.object(pad.desktop, "require_foreground")):
            self.controller.attach()
        self.child.poll.return_value = None
        with (patch.object(self.controller, "rows", return_value=[
                dict(event="button", button="A", slot=3, released=True, down_samples=1),
                dict(event="neutral", neutral_samples=2)]),
              patch.object(pad.desktop, "require_foreground")):
            self.controller.press("A")
        self.assertEqual(self.child.stdin.getvalue(), "A\n")

    def test_camera_pan_uses_one_direction_matched_neutral_receipt(self):
        self.controller.process, self.controller.slot = self.child, 1
        self.child.poll.return_value = None
        receipt = dict(event="camera_pan", command="PAN_RIGHT", samples=48, held_ms=750, neutral=True)
        with (patch.object(self.controller, "rows", return_value=[receipt]),
              patch.object(pad.desktop, "require_foreground")):
            self.assertEqual(self.controller.pan("right"), receipt)
            with self.assertRaises(RuntimeError):
                self.controller.pan("left")
            receipt["neutral"] = False
            with self.assertRaises(RuntimeError):
                self.controller.pan("right")
        self.assertEqual(self.child.stdin.getvalue(), "PAN_RIGHT\nPAN_LEFT\nPAN_RIGHT\n")

    def test_wrong_slot_stops_press_without_retry(self):
        self.controller.process = self.child
        self.controller.slot = 3
        self.child.poll.return_value = None
        with (patch.object(self.controller, "rows", return_value=[
                dict(event="button", button="A", slot=2, released=True, down_samples=1)]),
              patch.object(pad.desktop, "require_foreground")):
            with self.assertRaisesRegex(RuntimeError, "no retry"):
                self.controller.press("A")
        self.assertEqual(self.child.stdin.getvalue(), "A\n")

    def test_exited_helper_still_requires_its_removal_receipt(self):
        self.controller.process = self.child
        with patch.object(self.controller, "rows", return_value=[]):
            with self.assertRaisesRegex(RuntimeError, "removal was not verified"):
                self.controller.close()
        self.child.terminate.assert_not_called()


if __name__ == "__main__":
    unittest.main()
