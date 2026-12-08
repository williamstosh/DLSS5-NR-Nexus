import tempfile
from pathlib import Path
import unittest
from unittest import mock

import vfg_capture


class VfgPixelCaptureTests(unittest.TestCase):
    def test_first_turn_input_is_isolated_in_each_direction(self):
        owner = {"hwnd": 10, "pid": 20, "created": 30}
        with (mock.patch.object(vfg_capture, "clock", side_effect=range(50, 62)),
              mock.patch.object(vfg_capture.time, "sleep") as wait,
              mock.patch.object(vfg_capture.desktop, "move_camera") as move):
            events = vfg_capture.movement(owner, mock.Mock())
        self.assertEqual([event["dx"] for event in events], [180, 180, 180, -180, -180, -180])
        self.assertEqual(move.call_count, 6)
        self.assertEqual(wait.call_args_list[::4], [mock.call(.45), mock.call(.45)])
        self.assertEqual(events[3], {"dx": -180, "begin_qpc": 56, "end_qpc": 57})

    def test_pixel_receipt_requires_a_valid_frame_copied_before_input(self):
        directory = Path(__file__).resolve().parents[2] / "tmp"
        input_events = [{"begin_qpc": 100, "end_qpc": 103}]
        owner = {"hwnd": 10, "pid": 20, "created": 30}
        cases = (
            ("before_input", "0,80,95,0", "captured"),
            ("copied_during_input", "0,80,100,0", "missing_pre_turn_frame"),
            ("after_input", "0,101,105,0", "missing_pre_turn_frame"),
            ("masked", "0,80,95,1", "missing_pre_turn_frame"),
        )
        for name, row, expected in cases:
            with self.subTest(name=name), tempfile.TemporaryDirectory(dir=directory) as staging:
                target = Path(staging) / "vfg-4"
                child = mock.Mock(returncode=0)
                child.poll.side_effect = [None, 0, 0]

                def start_sampler(_argv, **_kwargs):
                    (target / "capture.ready").touch()
                    (target / "frames.bin").write_bytes(b"sample")
                    (target / "frames.csv").write_text(
                        "index,last_present_qpc,copy_done_qpc,protected_masked\n" + row + "\n", encoding="ascii")
                    (target / "capture-complete.txt").touch()
                    return child

                with mock.patch.object(vfg_capture.subprocess, "Popen", side_effect=start_sampler), \
                     mock.patch.object(vfg_capture, "movement", return_value=input_events) as turn:
                    check = mock.Mock()
                    result = vfg_capture.sample_pixels(Path("sampler.exe"), target, owner, check)
                    self.assertEqual(result, (input_events, expected))
                    turn.assert_called_once_with(owner, check)


if __name__ == "__main__":
    unittest.main()
