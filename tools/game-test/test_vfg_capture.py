from contextlib import nullcontext
import tempfile
from pathlib import Path
import unittest
from unittest import mock

import vfg_capture


class VfgCapCaptureTests(unittest.TestCase):
    def test_trace_space_is_independent_of_the_number_of_settings(self):
        self.assertEqual(vfg_capture.trace_limit_mib({}, 6), 1536)
        self.assertEqual(vfg_capture.trace_limit_mib({"trace_limit_mib": 640}, 6), 640)
        with self.assertRaises(ValueError):
            vfg_capture.trace_limit_mib({"trace_limit_mib": 0}, 6)

    def test_each_multiplier_has_its_own_natural_rate_and_distinct_cap_samples(self):
        self.assertEqual(vfg_capture.capture_arms({
            "multipliers": [2, 3], "cap_fps_by_multiplier": {"2": [116, 70], "3": [130, 110]}}),
            [(2, 0), (2, 116), (2, 70), (3, 0), (3, 130), (3, 110)])
        for limits in ({"4": [90]}, {"2": [70, 70]}, {"2": [False]}):
            with self.subTest(limits=limits), self.assertRaises(ValueError):
                vfg_capture.capture_arms({"multipliers": [2, 3], "cap_fps_by_multiplier": limits})

    def test_cap_arm_follows_the_uncapped_4x_in_the_same_capture(self):
        self.assertEqual(vfg_capture.capture_arms({}), [(3, None), (0, None), (2, None), (4, None)])
        self.assertEqual(vfg_capture.capture_arms({"multipliers": [4, 2], "cap_fps": 90}),
                         [(4, 0), (4, 90), (2, 0)])
        for options in ({"multipliers": [2], "cap_fps": 90}, {"multipliers": [4, 4], "cap_fps": 90},
                        {"cap_fps": True}, {"cap_fps": 0}):
            with self.subTest(options=options), self.assertRaises(ValueError):
                vfg_capture.capture_arms(options)

    def test_cap_only_change_uses_the_saved_setting_and_waits_for_readback(self):
        key = vfg_capture.OUTPUT_FPS_KEY
        status = {"model": 1, "multiplier": 4, "availability": 2, "presenter_generation": 17}
        states = [{"state": {"settings": {"NRIndependentFG": 1, key: fps}, "nvidia_vfg": status}}
                  for fps in (0, 0, 90)]
        client = mock.Mock()
        client.set.return_value = {"ok": True}
        client.status.side_effect = [{"state": {"available": False, "reason": "runtime_busy"}}, *states]
        with mock.patch.object(vfg_capture.time, "sleep"):
            changes, before = vfg_capture.selected_phase(client, 4, mock.Mock(), 90)
        client.set.assert_called_once_with(key, 90)
        self.assertEqual(changes, [{"ok": True}])
        self.assertEqual(before, states[-1]["state"])

    def test_cap_receipt_has_an_independent_window_and_pixel_directory(self):
        directory = Path(__file__).resolve().parents[2] / "tmp"
        key = vfg_capture.OUTPUT_FPS_KEY
        owner = {"hwnd": 10, "pid": 20, "created": 30}
        states = [{"settings": {key: fps}, "nvidia_vfg": {"presenter_generation": 17}} for fps in (0, 90)]
        client = mock.Mock()
        client.status.side_effect = [{"state": state} for state in states]
        with tempfile.TemporaryDirectory(dir=directory) as temporary:
            out = Path(temporary)
            with (mock.patch.object(vfg_capture, "context", return_value=(out, owner, {}, 80)),
                  mock.patch.object(vfg_capture, "read", return_value={"vfg_capture": {"multipliers": [4], "cap_fps": 90}}),
                  mock.patch.object(vfg_capture.camera_sweep, "verify_scene"),
                  mock.patch.object(vfg_capture.desktop, "require_foreground"),
                  mock.patch.object(vfg_capture, "Client", return_value=client),
                  mock.patch.object(vfg_capture, "trace", return_value=nullcontext({"etl_sha256": "sealed"})) as trace,
                  mock.patch.object(vfg_capture, "selected_phase", side_effect=[([], state) for state in states]),
                  mock.patch.object(vfg_capture, "runtime_modules", return_value={}),
                  mock.patch.object(vfg_capture, "sample_pixels", return_value=([], "not_requested")) as sample,
                  mock.patch.object(vfg_capture, "clock", side_effect=(100, 200, 300, 400)),
                  mock.patch.object(vfg_capture.time, "sleep")):
                vfg_capture.capture(out)
            trace.assert_called_once_with(out, owner, 384)
            self.assertEqual([call.args[1].name for call in sample.call_args_list], ["vfg-4", "vfg-4-cap-90"])
            baseline, = vfg_capture.read(out / "vfg-stages.json")
            cap = vfg_capture.read(out / "vfg-cap-stage.json")
            self.assertEqual((baseline["output_fps"], cap["output_fps"]), (0, 90))
            self.assertEqual((cap["baseline_start_qpc"], cap["start_qpc"], cap["end_qpc"]), (100, 300, 400))
            self.assertTrue(cap["same_presenter_generation"] and cap["output_fps_setting_held"])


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
