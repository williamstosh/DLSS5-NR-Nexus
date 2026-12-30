"""Offline timing joins and phase selection. No graphics adapter or capture data."""
import unittest

import numpy as np

import carrier_phase_quality as quality
from bridge_metrics import Receipt
from test_carrier_capture import xml_trace


def sample(offset, fg_only=True):
    stamps = range(1600 + offset, 1608 + offset, 2)
    frames, records = [], {}
    for i, stamp in enumerate(stamps):
        records[stamp] = dict(first=len(frames), frame=i, bridge=i + 100, app=i + 70, sdk=i + 10,
                              scan=[10 * i, 10 * i + 5], source_qpc=i * 60, submitted_qpc=i * 60 + 1)
        # Storage order: B then G. Even G has a one-code offset from the odd reference B.
        frames.extend(np.full((1, 192, 3), value, np.uint8) for value in (10 + offset * 4, 15))
    return quality.Sample(("same inputs",), {"hz": 3600, "requested_source_depth_dx11": 1}, records, frames, fg_only)


class PhaseQualityTests(unittest.TestCase):
    def test_decode_phase_fields(self):
        xml, _ = xml_trace(host_fields=dict(Stage="present", RecordedMask=1, FeatureBound=True, ColorOnly=False))
        events, _ = quality.carrier_capture.decode(xml, dict(qpc_frequency=1000, session="test"),
                                                   123, source_pid=456, phase_sample=True)
        host = next(e["properties"] for e in events if e["name"] == "StandaloneXeFGStreamline")
        self.assertEqual((host["Stage"], host["RecordedMask"], host["FeatureBound"], host["ColorOnly"]),
                         ("present", 1, 1, 0))

    def test_distinct_clocks_and_rejections(self):
        group = dict(token=72, screens=[80, 90], qpc=dict(ProxyPresentBeginQpc=50, ProxyPresentEndQpc=52))
        row = dict(submitted_qpc=40, presented_qpc=55, source_qpc=18, visible=True, editing=False,
                   redraw=False, present_result=0)
        src = dict(present_qpc=15, return_qpc=21, width=960, height=540, status=0, depth_generation=1, depth_bound=1)
        displays = {t: [Receipt(t, 0, True, role, (1, 2), 72, i + 1, 2)] for i, (t, role) in
                    enumerate(zip(group["screens"], "GB"))}
        self.assertEqual(quality.link(group, displays, [row], [src]), (row, src))
        for bad, rows, source in ((dict(group, token=73), [row], [src]), (group, [row, row], [src]),
                                  (group, [row], [src, src]), (group, [row], [dict(src, return_qpc=17)]),
                                  (group, [row], [dict(src, depth_bound=0)])):
            with self.assertRaises(ValueError):
                quality.link(bad, displays, rows, source)
        displays[80][0] = displays[80][0]._replace(role="B")
        with self.assertRaises(ValueError):
            quality.link(group, displays, [row], [src])

    def test_consumer_scope(self):
        row = dict(submitted_qpc=40, presented_qpc=55)
        fields = dict(Motion="nvof", Depth="plane", Output="0x31", OutputDevice="7", OutputView="0",
                      OutputGeneration="5", Epoch="6", Sequence="42")
        events = [dict(name="SceneConsumer", qpc=48, properties=dict(fields, Consumer=name)) for name in ("fg", "nr", "sr")]
        late = dict(events[1], qpc=56)
        self.assertEqual(quality.consumers([events[0], late], row, "nvof", True, "plane")[1], 42)
        self.assertEqual(quality.consumers(events, row, "nvof", False, "plane")[1], 42)
        with self.assertRaises(ValueError):
            quality.consumers(events, row, "nvof", True, "plane")
        for field in (dict(Sequence="43"), dict(OutputGeneration="8"), dict(Motion="amd"), dict(Depth="discovered")):
            other = dict(events[0], properties=dict(events[0]["properties"], **field))
            with self.assertRaises(ValueError):
                quality.consumers([other, *events[1:]], row, "nvof", False, "plane")

        archive = [dict(e, properties=dict(e["properties"], Depth="discovered")) for e in events]
        self.assertEqual(quality.consumers(archive, row, "nvof", False, "discovered")[1], 42)
        with self.assertRaises(ValueError):
            quality.consumers(archive, row, "nvof", False, "plane")

    def test_source_depth_contract(self):
        for mode in (0, 1, 2):
            self.assertEqual(quality.expected_depth(0, mode, False), "plane")
            self.assertEqual(quality.expected_depth(1, mode, False), "discovered")
        self.assertEqual(quality.expected_depth(0, 2, True), "discovered")
        with self.assertRaises(ValueError):
            quality.expected_depth(0, 0, True)

    def test_identical_fg_only_endpoints_and_reference(self):
        a, b, c, d = [sample(i) for i in (0, 0, 1, 1)]
        result = quality.analyze(a, b, c)
        self.assertEqual(result["common_midpoints"], [1603, 1605])
        self.assertEqual(result["averages"]["mae_8bit"]["reconstructed"], 1)
        self.assertTrue(all(r["same_endpoints"] for r in result["pairs"]))
        b.base(1602)[0, 0, 0] += 1
        self.assertEqual(quality.analyze(a, b, c)["common_midpoints"], [1605])
        d.base(1605)[0, 0, 0] += 1
        self.assertEqual(quality.analyze(a, b, c, d)["n"], 0)

    def test_depth_requests_are_per_path_and_stable_across_phases(self):
        a, b, c, d = [sample(i) for i in (0, 0, 1, 1)]
        self.assertFalse(quality.analyze(a, b, c, d)["different_source_depth_settings"])
        a.summary["requested_source_depth_dx11"] = 0
        self.assertFalse(quality.analyze(a, b, c, d)["different_source_depth_settings"])
        for arm, mode in zip((a, b, c, d), (0, 2, 0, 2)):
            arm.summary["requested_source_depth_dx11"] = mode
        result = quality.analyze(a, b, c, d)
        self.assertTrue(result["different_source_depth_settings"])
        self.assertEqual(result["n"], 2)
        d.summary["requested_source_depth_dx11"] = 1
        with self.assertRaisesRegex(ValueError, "depth settings"):
            quality.analyze(a, b, c, d)

    def test_two_distinct_full_chain_references_and_gaps(self):
        a, b, c, d = [sample(i, False) for i in (0, 0, 1, 1)]
        for stamp in b.accepted:
            b.generated(stamp)[:] = 17
            b.base(stamp)[:] = 12
        for stamp in d.accepted:
            d.base(stamp)[:] = 18
        result = quality.analyze(a, b, c, d)
        self.assertEqual(result["n"], 2)
        self.assertEqual(result["averages"]["C"]["psnr_db"]["a_better"], 2)
        self.assertEqual(result["averages"]["D"]["psnr_db"]["a_better"], 0)
        d.accepted[1605]["app"] += 1
        self.assertEqual(quality.analyze(a, b, c, d)["common_midpoints"], [1603])
        del b.accepted[1602]
        self.assertEqual(quality.analyze(a, b, c, d)["n"], 0)
        d.signature = ("different inputs",)
        with self.assertRaises(ValueError):
            quality.analyze(a, b, c, d)


if __name__ == "__main__":
    unittest.main()
