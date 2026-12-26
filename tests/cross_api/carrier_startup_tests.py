# SPDX-License-Identifier: MIT
"""CPU-only synthetic receipt checks. No process, ETW or graphics calls."""

from unittest import TestCase, main

import carrier_startup as startup
from bridge_metrics import Packet, Receipt


IDENTITY = dict(schema=1, source_pid=10, processor_pid=11, session_qpc=142, generation=1)
SESSION = dict(IDENTITY, type="session", frequency=1000, source_bits=32, laa=False,
               api=0xb000, source_window=20, output_window=21)


def frame(submit, visible):
    return dict(IDENTITY, type="frame", sequence=submit, visible=visible, display_epoch=1+visible,
                source_qpc=submit-15, source_submitted_qpc=submit-6, acquired_qpc=submit-3,
                submitted_qpc=submit, presented_qpc=submit+20, ready_value=submit,
                editing=False, redraw=False, present_result=0)


def scan(stamp, hwnd=20, *, chain=1, plane=(0, 0), hardware=True, start=None):
    d = Receipt(stamp, stamp+int(hardware), hardware, "U", plane, 0, 0, 0)
    return Packet(chain, start or stamp-3, "S", hwnd, [d])


class ColdStartup(TestCase):
    def setUp(self):
        self.report = dict(session=SESSION, launch_qpc=100, ready_qpc=125, end_qpc=500)
        self.frames = [frame(150, False), frame(300, True), frame(370, True)]
        self.source = dict(pid=10, hz=1000, reason=None, packets=[scan(150), scan(250)])
        self.output = dict(pid=11, hz=1000, reason=None, packets=[scan(318, 21, plane=(0, 1))])

    def result(self):
        return startup.cold_metrics(self.report, self.frames, self.source, self.output)

    def missing(self, reason):
        value = self.result()
        self.assertFalse(value["gap_available"])
        self.assertEqual(value["gap_reason"], reason)
        self.assertIsNone(value["first_hardware_gap_ms"])
        self.assertIsNone(value["maximum_observed_gap_ms"])

    def test_edge_retains_early_source_and_retirement_order(self):
        feed = startup.ColdFeed(None, 10, 1, 0, 1000)
        feed.add(SESSION)
        for f in self.frames[::-1]:
            feed.add(f)
        self.frames = feed.frames
        result = self.result()
        self.assertTrue(result["ready_by_first_submit"])
        self.assertEqual(result["hidden_frames"], 1)
        self.assertEqual(result["last_hidden_return_qpc"], 170)
        self.assertEqual(result["first_visible_submit_qpc"], 300)
        self.assertEqual(result["first_hardware_gap_ms"], 68)
        self.assertEqual(result["maximum_observed_gap_ms"], 100)

    def test_source_in_flight(self):
        self.source["packets"].append(scan(312, start=290))
        self.assertEqual(self.result()["first_hardware_gap_ms"], 6)

    def test_unresolved_and_os_are_not_hardware(self):
        self.source["packets"] += [scan(265, hardware=False), Packet(1, 275, "U", 20, []),
                                   Packet(1, 350, "D", 20, []), Packet(1, 380, "U", 0, [])]
        s = self.result()["source"]
        self.assertEqual([s[k] for k in ("H", "O", "U", "D")], [2, 1, 1, 1])
        self.assertEqual(s["by_submit"]["before_visible_submit"]["roles"], {"U": 3})
        self.assertEqual(s["raw"]["U"], 2)
        self.assertEqual(self.result()["first_hardware_gap_ms"], 68)
        self.source["packets"] = self.source["packets"][2:]
        self.missing("source_missing_hardware")

    def test_no_inferred_visibility(self):
        self.frames = self.frames[:1]
        self.missing("missing_hidden_to_visible_edge")
        self.frames = [frame(300, True)]
        self.missing("missing_hidden_to_visible_edge")

    def test_late_trace(self):
        self.report["ready_qpc"] = 301
        self.missing("late_collector")

    def test_other_owner_or_plane(self):
        self.source["packets"].append(scan(270, 45))
        self.missing("source_conflicting_hardware_owner")
        self.source["packets"][-1] = scan(270, chain=2)
        self.missing("source_ambiguous_chain_or_plane")
        self.source["packets"][-1] = scan(270, plane=(0, 1))
        self.missing("source_ambiguous_chain_or_plane")
        self.source["packets"].pop()
        self.output["packets"] = [scan(318, 21, plane=(1, 0))]
        self.missing("different_display_sources")

    def test_ownership_overlap_or_unordered(self):
        self.source["packets"].append(scan(318))
        self.missing("overlapping_scan_ownership")
        self.source["packets"][-1] = scan(250)
        self.missing("source_unordered_hardware")
        self.source["packets"].pop()
        self.output["packets"].insert(0, scan(225, 21, plane=(0, 1)))
        self.missing("overlapping_scan_ownership")

    def test_wrong_session_bad_clock_or_etw_loss(self):
        for key, value in (("reason", "collector_lost_1"), ("pid", 10), ("hz", 500)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.output = dict(self.output, **{key: value})
                self.result()
            self.setUp()
        self.output["packets"] = [scan(318, 21, start=325)]
        with self.assertRaises(ValueError):
            self.result()

    def test_reject_rebind_mismatched_clock_drop_and_generation(self):
        feed = startup.ColdFeed(None, 10, 1, 0, 1000)
        feed.add(SESSION)
        for row in (SESSION, dict(IDENTITY, type="output"), dict(IDENTITY, type="memory", records_dropped=1),
                    dict(self.frames[0], processor_pid=51), dict(self.frames[0], generation=2),
                    dict(self.frames[0], source_qpc=500)):
            with self.subTest(row=row), self.assertRaises(ValueError):
                feed.add(row)
        for bad in (dict(SESSION, laa=True), dict(SESSION, source_bits=64), dict(SESSION, source_window=21)):
            with self.assertRaises(ValueError):
                startup.ColdFeed(None, 10, 1, 0, 1000).add(bad)


if __name__ == "__main__":
    main()
