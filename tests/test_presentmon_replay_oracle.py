import tempfile
import unittest
from pathlib import Path

from presentmon_replay_oracle import audit


class ReplayOracle(unittest.TestCase):
    def test_only_the_same_native_present_and_token_can_match(self):
        frames = [{"swapchain": 42, "dxgi_start": 20, "screen_corrected": 245, "screen_basis": "nvidia_flip_request"}]
        whole = {"frames": [{"swapchain": 42, "dxgi_start": 20, "qpc": 270, "present": 100}]}
        groups = {"groups": [{"source": 7, "submit": [20]}]}
        timing = {"samples": [{"token": 7, "input_qpc": 12}]}
        with tempfile.TemporaryDirectory() as folder:
            wire = Path(folder) / "sample.wire"
            wire.write_text(
                "NPM1 HELLO 1000 5\nNPM1 STATUS ready 0\n"
                "NPM1 P 42 20 S 1 9 0\nNPM1 D 42 20 270 B 12 0 H 0 1 100 7 1 1 245\n"
                "NPM1 P 88 20 S 1 9 0\nNPM1 D 88 20 270 U 0 0 O -1 -1 -1 0 0 0 270\n"
                "NPM1 STATUS ended 0\n")
            report = audit(wire, frames, whole, groups, timing)
            chain = report["chains"]["42"]
            self.assertEqual(chain["overlap"]["exact_whole"], 1)
            self.assertEqual(chain["overlap"]["correct_group_token_phase_count"], 1)
            self.assertEqual(chain["overlap"]["pcl_reference_token_overlap"], 1)
            self.assertEqual(chain["matched_pcl_input_token"], 1)
            self.assertEqual(chain["delta_to_native_endpoint_ms"]["median"], 25)
            self.assertEqual(report["chains"]["88"]["overlap"], {})
            self.assertEqual(report["chains"]["88"]["input_to_H_base_ms"]["n"], 0)
            frames.append(frames[0])
            whole["frames"].append(whole["frames"][0])
            ambiguous = audit(wire, frames, whole, groups)
            self.assertEqual(ambiguous["chains"]["42"]["overlap"], {})
            wire.write_text("NPM1 HELLO 1000 5\nNPM1 P 42 20 S 2 9 0\n")
            with self.assertRaisesRegex(ValueError, "incomplete wire"):
                audit(wire)


if __name__ == "__main__":
    unittest.main()
