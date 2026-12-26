"""Synthetic carrier diagnostics and same-clock PresentMon receipts."""
import json
import tempfile
import unittest
from pathlib import Path

from bridge_metrics import read_wire, reduce_bridge, source_handoff_scans


HEADER = dict(schema=1, type="session", source_pid=10, processor_pid=20, generation=1, session_qpc=10,
              source_window=41, output_window=42, frequency=1000, source_bits=32, laa=False)


def frame(n, **changes):
    t = n * 10
    return dict(dict(type="frame", sequence=n, ready_value=n, display_epoch=1, visible=True, redraw=False,
                     editing=False, source_qpc=t, input_qpc=None, source_submitted_qpc=t + 1,
                     acquired_qpc=t + 2, submitted_qpc=t + 3, presented_qpc=t + 6,
                     present_result=0, gpu_copy_us=17.5), **changes)


def session(frames, samples=(), header=HEADER, dropped=0):
    identity = {k: header[k] for k in ("schema", "source_pid", "processor_pid", "generation", "session_qpc")}
    last = dict(type="memory", qpc=8000, end_qpc=8001, final=True, records_written=len(frames),
                records_dropped=dropped, busy=13, replaced=15, superseded=8)
    return [dict(header)] + [dict(identity, **r) for r in (*frames, *samples, last)]


def handoff():
    return [dict(HEADER, type="output", phase=phase, display_epoch=epoch, sequence=seq, qpc=qpc, hr=0, flags=3)
            for phase, epoch, seq, qpc in (("source", 2, 7, 67), ("created", 3, 7, 81), ("visible", 4, 9, 98))]


def packet(n, role="B", chain=7, window=42, basis="H", group="", raw=None):
    start = n * 10 + 3
    if raw is None:
        raw = {"B": 2, "G": 50, "R": 3, "U": 0}[role]
    os_stamp = start + (1 if basis == "H" else 2)
    extra = group or f"0 0 0 {os_stamp}"
    return (f"NPM1 P {chain} {start} S 1 {window} 1\n"
            f"NPM1 D {chain} {start} {start + 2} {role} 0 {raw} {basis} 0 1 {n} {extra}\n")


def wire(packets, pid=20, hz=1000):
    return (f"NPM1 HELLO {hz} {pid}\nNPM1 STATUS ready 0\nNPM1 TIMING 3000 2900 2800 0 1 0\n"
            + "".join(packets) + "NPM1 STATUS ended 0\n")


class BridgeMetrics(unittest.TestCase):
    def setUp(self):
        root = Path(__file__).resolve().parents[2] / "tmp"
        root.mkdir(exist_ok=True)
        folder = tempfile.TemporaryDirectory(dir=root)
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name)

    def reduce(self, rows, *traces, **options):
        log = self.path / "bridge.jsonl"
        log.write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")
        wires = []
        for index, text in enumerate(traces):
            path = self.path / f"{index}.npm1"
            path.write_text(text, encoding="utf-8-sig")
            wires.append(path)
        return reduce_bridge(log, wires, **options)["sessions"]

    def test_histograms_and_shared_source_input(self):
        rows = session([frame(10), frame(12, input_qpc=119, gpu_copy_us=None), frame(13, input_qpc=119)])
        data, = self.reduce(rows)
        self.assertEqual(data["display"]["reason"], "no_collector")
        self.assertEqual(data["source_callback_fps"], 100)
        self.assertEqual(data["skipped_source_sequences"], 1)
        self.assertAlmostEqual(data["retained_sources"]["fps"], 1000 / 15)
        self.assertIsNone(data["retained_sources"]["one_percent_low"])
        times = data["timings"]
        self.assertEqual(times["input_observed_to_capture"]["n"], 1)
        self.assertEqual(times["input_observed_to_present_return"]["p50_ms"], 7)
        self.assertEqual(times["post_to_acquire"]["p50_ms"], 1)
        self.assertEqual(times["gpu_copy"]["n"], 2)
        self.assertAlmostEqual(times["gpu_copy"]["p95_ms"], .0175)
        self.assertEqual(data["resources"]["counters"]["busy"], 13)
        self.assertEqual(data["resources"]["counters"]["replaced"], 15)
        self.assertIsNone(data["resources"]["processor_gpu"]["local_usage"])
        self.assertNotIn("acquire_wait", times)

    def test_rebuilt_output_never_combines_epochs_at_a_reused_address(self):
        rows = session([frame(10), frame(11), frame(12, display_epoch=2), frame(13, display_epoch=2)])
        event = dict(HEADER, type="output", sequence=12, qpc=120, display_epoch=2, flags=1, hr=0)
        trace = wire(packet(i) for i in range(10, 14))
        data, = self.reduce([*rows[:3], event, *rows[3:]], trace)
        self.assertTrue(data["diagnostics_complete"])
        self.assertEqual(data["records"], 4)
        self.assertFalse(data["display"]["available"])
        self.assertEqual(data["display"]["reason"], "output_rebuilt")
        before, = self.reduce([*rows[:3], event, *rows[3:]], trace, end_qpc=120)
        self.assertEqual(before["display"]["displayed"], 2)
        for change in (dict(hr=-1), dict(output_window=17), dict(flags=-1), dict(sequence=0)):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "output rebuild"):
                self.reduce([*rows[:3], dict(event, **change), *rows[3:]], trace)

    def test_phased_handoff_excludes_hidden_present_and_checks_complete_triplet(self):
        frames = session([frame(5), frame(6), frame(9, display_epoch=3, visible=False),
                          frame(10, display_epoch=4), frame(11, display_epoch=4)])
        source, created, visible = handoff()
        rows = [*frames[:3], source, created, visible, frames[4], frames[3], *frames[5:]]
        data, = self.reduce(rows, wire(packet(i) for i in range(5, 12)))
        self.assertTrue(data["diagnostics_complete"])
        self.assertFalse(data["steady_state"])
        self.assertEqual(data["display"]["reason"], "output_rebuilt")
        self.assertEqual(data["output_handoffs"][0]["last_hidden_sequence"], 9)
        self.assertEqual(data["active_frames"], 4)
        self.assertEqual([part["display_epoch"] for part in data["output_intervals"]], [1, 4])
        for bad in (dict(phase="unknown"), dict(qpc=80), dict(qpc=94), dict(display_epoch=5),
                    dict(sequence=10), dict(phase="created"), dict(phase=None)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.reduce([*rows[:5], dict(visible, **bad), *rows[6:]])
        with self.assertRaises(ValueError):
            self.reduce(rows[:5])
        for change in (dict(sequence=8), dict(flags=7)):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "request changed"):
                self.reduce([*rows[:4], dict(created, **change), *rows[5:]])
        with self.assertRaises(ValueError):
            self.reduce([*rows[:7], dict(rows[7], visible=True), *rows[8:]])
        for i, sequence in ((2, 7), (6, 9)):
            with self.assertRaisesRegex(ValueError, "crossed a handoff"):
                self.reduce([*rows[:i], dict(rows[i], sequence=sequence), *rows[i + 1:]])

    def test_handoff_requires_an_independent_source_wire_and_unambiguous_hardware(self):
        path = self.path / "sample.npm1"

        def parse(*packets, pid=10):
            path.write_text(wire(packets, pid=pid))
            return read_wire(path)

        def scan(source):
            return source_handoff_scans(HEADER, dict(source_qpc=67, visible_qpc=98, source_epoch=2, visible_epoch=4,
                first_hidden_window_qpc=70, last_hidden_window_qpc=90), source, carrier, segments)

        carrier = parse(packet(6), packet(10), pid=20)
        segments = [dict(display_epoch=epoch, chain=7, first_submit_qpc=lo, last_present_return_qpc=hi, available=True)
                    for epoch, lo, hi in ((1, 53, 66), (4, 103, 116))]
        source = parse(packet(7, role="U", window=41), packet(8, role="U", window=41))
        result = scan(source)
        self.assertEqual(result["maximum_observed_gap_ms"], 20)
        self.assertEqual(result["hardware_between_hidden_polls"], 2)
        at_edge = packet(9, role="U", window=41).replace(" 95 U ", " 98 U ")
        after = packet(9, role="U", window=41, basis="O").replace(" 95 U ", " 99 U ").replace(" 95\n", " 99\n")
        for receipt, expected in ((at_edge, (1, 0)), (after, (0, 1))):
            late = scan(parse(packet(7, role="U", window=41), packet(8, role="U", window=41), receipt))
            self.assertEqual((late["outside_handoff_hardware"], late["outside_handoff_os_only"]), expected)
            self.assertEqual((late["hardware"], late["os_only"], late["maximum_observed_gap_ms"]), (2, 0, 20))
            self.assertEqual(late["matching_hwnd_packets"], 3)
        self.assertEqual(scan(parse(at_edge))["reason"], "no_source_hardware_receipt")
        for bad in (dict(pid=20), dict(hz=1), dict(reason="lost")):
            with self.assertRaises(ValueError):
                scan(dict(source, **bad))
        with self.assertRaises(ValueError):
            scan(parse(packet(7, role="G", window=41)))
        self.assertEqual(scan(parse(packet(7, role="U", window=41, basis="O")))["reason"], "no_source_hardware_receipt")
        self.assertEqual(scan(parse(packet(7, role="U", window=42)))["reason"], "no_source_displays")
        self.assertEqual(scan(parse(packet(7, role="U", window=41), packet(8, role="U", window=41, chain=8)))["reason"],
                         "ambiguous_source_chain")
        self.assertFalse(scan(parse(packet(7, role="U", window=41), packet(8, role="U", window=42)))["available"])
        known = packet(7, role="U", window=41)
        unknown = "NPM1 P 7 80 U 0 0 0\nNPM1 P 7 81 D 0 0 0\n"
        clean = scan(parse(known, unknown, packet(8, role="U", window=0, basis="O")))
        self.assertEqual((clean["hardware"], clean["unbound_nonhardware_packets"]), (1, 3))
        self.assertFalse(scan(parse(known, packet(8, role="U", window=0)))["available"])
        conflict = scan(parse(known, packet(8, role="U", window=42, basis="O")))
        self.assertFalse(conflict["available"])
        self.assertEqual(conflict["conflicting_nonhardware_packets"], 1)

    @staticmethod
    def observed(n, *, acquired=None, presented=None, pending=None, ready=None, pacing=None, reusable=None, **values):
        acquired = n * 10 + 9 if acquired is None else acquired
        return frame(n, acquired_qpc=acquired, submitted_qpc=acquired + 1,
                     presented_qpc=acquired + 2 if presented is None else presented,
                     source_fence_pending_qpc=pending, source_fence_ready_qpc=ready,
                     pacing_ready_qpc=pacing, copy_reusable_qpc=reusable, **values)

    def test_acquire_wait_strict_separation_and_intervals(self):
        frames = [self.observed(10, acquired=105, presented=130),
                  self.observed(11, acquired=136, presented=140, pending=112, ready=119, pacing=125),
                  self.observed(12, acquired=155, presented=160, pending=151, ready=154, pacing=148, reusable=145),
                  self.observed(13, acquired=175, presented=180, pending=163, ready=166, pacing=162, reusable=165),
                  self.observed(21, acquired=220, presented=225, pending=216, reusable=170)]
        # Slot retirement order is not the order in which Present ran.
        frames[0], frames[1] = frames[1], frames[0]
        report, = self.reduce(session(frames))
        timing = report["timings"]
        self.assertEqual(timing["post_to_acquire"]["n"], 5)
        wait = timing["acquire_wait"]
        self.assertEqual(wait["classification"], dict(output=1, source_gpu=2, unknown=2))
        self.assertEqual(wait["unknown_reasons"], dict(missing_history=1, overlap=1))
        self.assertEqual(wait["latest_gate"], dict(previous_present_return=1, pacing_ready=1, copy_reusable=1, post=1))
        self.assertEqual(wait["post_to_gate"]["p50_ms"], 23)
        self.assertEqual(wait["gate_to_acquire"]["p50_ms"], 8)
        self.assertEqual(wait["source_ready_lower_bound"]["n"], 4)
        self.assertEqual(wait["source_ready_upper_bound"]["n"], 3)
        self.assertEqual(wait["source_ready_upper_bound"]["p95_ms"], 35)
        self.assertEqual(wait["source_ready_bracket"]["p50_ms"], 3)
        self.assertEqual(wait["source_after_gate_min"]["mean_ms"], 4)
        self.assertEqual(wait["output_after_source_min"]["mean_ms"], 11)

    def test_acquire_wait_equal_or_absent_evidence_stays_unknown(self):
        rows = session([self.observed(10), self.observed(12, ready=124, pacing=124, reusable=124),
                        self.observed(14, ready=141, pacing=145), self.observed(16),
                        self.observed(18, ready=187, pacing=188), self.observed(20, pending=201)])
        data, = self.reduce(rows)
        wait = data["timings"]["acquire_wait"]
        self.assertEqual(wait["classification"], dict(output=1, source_gpu=0, unknown=5))
        self.assertEqual(wait["unknown_reasons"], dict(missing_history=1, overlap=3, no_fence_observation=1))
        self.assertEqual(wait["latest_gate"]["tie"], 1)
        self.assertEqual(wait["source_ready_bracket"]["n"], 0)
        self.assertIsNone(wait["source_after_gate_min"]["p95_ms"])
        self.assertEqual(wait["output_after_source_min"]["p95_ms"], 1)

    def test_acquire_wait_does_not_cross_boundaries_or_use_bad_clocks(self):
        frames = [self.observed(10), self.observed(12, pending=123),
                  self.observed(14, pending=143, visible=False), self.observed(16, pending=163),
                  self.observed(18, pending=183, display_epoch=2), self.observed(20, pending=203, display_epoch=2)]
        report, = self.reduce(session(frames), start_qpc=120)
        wait = report["timings"]["acquire_wait"]
        self.assertEqual(wait["classification"], dict(output=0, source_gpu=1, unknown=3))
        self.assertEqual(wait["source_ready_lower_bound"]["n"], 4)
        self.assertEqual(wait["post_to_gate"]["n"], 1)
        incomplete, = self.reduce(session(frames, dropped=1))
        self.assertEqual(incomplete["timings"]["acquire_wait"]["unknown_reasons"], dict(missing_history=5))

        rows = session([self.observed(10), self.observed(12, pending=120), self.observed(14, ready=150),
                        self.observed(16, pending=166, ready=164), self.observed(18, pacing=True),
                        self.observed(20, reusable=0), frame(22)])
        data, = self.reduce(rows)
        wait = data["timings"]["acquire_wait"]
        self.assertEqual(data["timings"]["post_to_acquire"]["n"], 7)
        self.assertEqual(wait["unknown_reasons"], dict(missing_history=1, invalid_observation=5, not_recorded=1))
        self.assertEqual(wait["source_ready_lower_bound"]["n"], 0)
        self.assertEqual(wait["post_to_gate"]["n"], 0)

    def test_true_output_only_and_correct_low_threshold(self):
        numbers = range(10, 112)
        frames = [frame(n) for n in numbers]
        # The GPU can retire mailbox slots in a different order.
        frames[0], frames[1] = frames[1], frames[0]
        packets = [packet(n, "B" if n % 2 else "G", raw=0,
                          group=f"{n // 2} {n % 2 + 1} 2 {n*10+5}") for n in numbers]
        output, = self.reduce(session(frames), wire([packet(10, chain=22, window=41), *packets]))
        display = output["display"]
        self.assertEqual((display["chain"], display["base"], display["generated"]), (7, 51, 51))
        self.assertEqual(display["complete_sdk_groups"], {2: 51})
        self.assertEqual(display["complete_sdk_group_clocks"], {"HH": 51})
        self.assertEqual(display["clock_domains"]["os_only"]["receipts"], 0)
        self.assertEqual(display["cadence"]["fps"], 100)
        self.assertEqual(display["cadence"]["one_percent_low"], 100)
        self.assertEqual(display["cadence"]["p95_ms"], 10)
        self.assertEqual(display["displayed_base_fps"], 50)
        self.assertIsNone(display["pcl_ms"])

    def test_client_target_uses_only_contiguous_visible_samples(self):
        def sized(n, width, **flags):
            return frame(n, client_width=width, client_height=720, **flags)

        frames = [sized(9, 50), sized(10, 640), sized(11, 1280), sized(12, 1280),
                  sized(13, 50, visible=False), sized(14, 640), sized(15, 50, editing=True),
                  sized(16, 1280), sized(17, 50, redraw=True), sized(18, 640),
                  sized(19, 50, present_result=1), sized(20, 1280), frame(21),
                  sized(22, 640), sized(23, 1280, display_epoch=2), sized(24, 0, display_epoch=2),
                  sized(25, True, display_epoch=2), sized(26, 50, display_epoch=2)]
        result, = self.reduce(session(frames), start_qpc=100, end_qpc=266)
        client = result["client_size"]
        self.assertTrue(client["available"])
        self.assertEqual((client["samples"], client["missing"]), (9, 3))
        self.assertEqual((client["comparisons"], client["changes"]), (2, 1))
        self.assertEqual(client["sizes"], [dict(width=640, height=720, frames=4),
                                           dict(width=1280, height=720, frames=5)])
        legacy = self.reduce(session([frame(1), frame(2)]))[0]["client_size"]
        self.assertFalse(legacy["available"])
        self.assertEqual(legacy["missing"], 2)
        self.assertIsNone(legacy["changes"])

    def test_hidden_redraw_edit_restart_and_crop_do_not_bridge_gaps(self):
        rows = session([frame(9), frame(10), frame(11), frame(12, redraw=True), frame(13, visible=False),
                        frame(14, editing=True), frame(15, present_result=1), frame(30, display_epoch=7),
                        frame(31, display_epoch=7), frame(51, display_epoch=8), frame(52, display_epoch=8)])
        trace = wire([packet(n) for n in range(9, 54)])
        data, = self.reduce(rows, trace, start_qpc=100, end_qpc=526)
        self.assertEqual(data["active_segments"], 3)
        self.assertEqual([i["display_epoch"] for i in data["output_intervals"]], [1, 7, 8])
        self.assertEqual(data["output_intervals"][0],
                         dict(display_epoch=1, first_submit_qpc=103, last_present_return_qpc=116))
        self.assertEqual(data["active_frames"], 5)
        self.assertEqual(data["excluded"]["present_not_ok"], 1)
        self.assertEqual(data["display"]["displayed"], 5)
        self.assertEqual(data["display"]["cadence"]["intervals"], 2)
        self.assertEqual((data["display"]["hardware_intervals"], data["display"]["hardware_fps"]), (2, 100))
        domain = data["display"]["clock_domains"]["hardware"]
        self.assertEqual(domain["by_role"]["base"]["event_cadence"]["intervals"], 2)
        self.assertEqual(data["display"]["cadence"]["fps"], 100)
        self.assertIsNone(data["resources"]["counters"])

    def test_hardware_rate_is_independent_of_os_coverage_and_repeat_rows(self):
        rows = session([frame(n) for n in range(10, 16)])
        packets = [packet(10), packet(11, "G", basis="O"), packet(12, "R"), packet(13, "G"),
                   packet(14, "B", raw=0), packet(15, "B", basis="O")]
        d = self.reduce(rows, wire(packets))[0]["display"]
        self.assertEqual(d["basis"], "os")
        self.assertEqual((d["base"], d["generated"], d["repeated"], d["unknown"]), (2, 2, 1, 1))
        self.assertEqual((d["hardware_base"], d["hardware_generated"], d["hardware_repeated"],
                          d["hardware_unknown"]), (1, 1, 1, 1))
        self.assertEqual(d["hardware_displays"], 4)
        self.assertEqual((d["hardware_intervals"], d["hardware_fps"]), (2, 50))
        self.assertEqual(d["clock_domains"]["hardware"]["event_cadence"]["fps"], 75)
        self.assertAlmostEqual(d["cadence"]["fps"], 4000 / 51)  # Auxiliary OS 104 to OS-only 155.
        for missing in ([packet(10, basis="O"), packet(11, basis="O")],
                        [packet(10), packet(11, "R"), packet(12, basis="O")],
                        [packet(10), "NPM1 P 7 113 U 0 42 1\n", packet(12)]):
            data = self.reduce(rows, wire(missing))[0]["display"]
            self.assertIsNone(data["hardware_fps"])
            self.assertEqual(data["hardware_intervals"], 0)

    def test_hardware_rate_rejects_clock_and_id_conflicts_without_reclassifying_receipts(self):
        rows = session([frame(n) for n in range(10, 14)])
        for bad in (packet(12).replace("0 1 12 ", "0 1 10 "), packet(12).replace("0 1 12 ", "0 1 0 "),
                    packet(12).replace("0 1 12 ", "0 1 9 ")):
            display = self.reduce(rows, wire([packet(10), packet(11, basis="O"), bad, packet(13)]))[0]["display"]
            self.assertIsNone(display["hardware_fps"])
            self.assertEqual(display["hardware_base"], 3)
            self.assertEqual(display["clock_domains"]["hardware"]["nonrepeat"]["reason"],
                             "invalid_hardware_present_id")
            self.assertEqual(display["cadence"]["fps"], 100)
        trace = wire([packet(10), packet(11, "R").replace("113 115 R", "113 126 R"),
                      packet(12), packet(13, basis="O")])
        display = self.reduce(rows, trace)[0]["display"]
        self.assertIsNone(display["hardware_fps"])
        self.assertEqual(display["hardware_repeated"], 1)
        self.assertEqual(display["cadence"]["intervals"], 2)

    def test_repeated_unknown_and_mixed_clocks(self):
        rows = session([frame(n) for n in range(10, 14)])
        trace = wire([packet(10), packet(11, "R"), packet(12, "B", basis="O", raw=0),
                      packet(13, "G", raw=0, group="0 0 0 134 2 1 12 1 1")])
        metrics = self.reduce(rows, trace)[0]["display"]
        self.assertEqual(metrics["basis"], "os")
        self.assertEqual((metrics["base"], metrics["generated"], metrics["repeated"], metrics["unknown"]), (1, 1, 1, 1))
        self.assertEqual(metrics["cadence"]["frames"], 3)
        self.assertEqual(metrics["cadence"]["p95_ms"], 21)
        self.assertEqual(metrics["clock_domains"]["hardware"]["receipts"], 3)
        self.assertEqual(metrics["clock_domains"]["os_only"]["by_role"]["unknown"]["receipts"], 1)
        self.assertIsNone(metrics["displayed_base_fps"])

    def test_ffx_physical_writer_requires_source_and_does_not_infer_groups(self):
        rows = session([frame(10), frame(11), frame(12)])
        trace = wire([packet(10, "G", raw=0, group="0 0 0 104 2 7 18 1 4"),
                      packet(11, "B", raw=0, group="0 0 0 114 1 7 18 0 4"),
                      packet(12, "U")])
        display = self.reduce(rows, trace)[0]["display"]
        self.assertEqual((display["generated"], display["base"], display["unknown"]), (1, 1, 1))
        self.assertEqual(display["complete_sdk_groups"], {})
        self.assertIsNone(display["pcl_ms"])
        for suffix in ("2 7 0 1 4", "2 0 18 1 4", "2 7 18 2 4", "2 7 18 1 5"):
            with self.subTest(suffix=suffix), self.assertRaisesRegex(ValueError, "writer receipt"):
                self.reduce(rows, trace.replace("2 7 18 1 4", suffix))

    def test_carrier_direct_writer_needs_its_own_visible_source(self):
        rows = session([frame(10), frame(11), frame(12)])
        trace = wire([packet(10, raw=0, group="0 0 0 104 1 1 10 0 5"),
                      packet(11, raw=1, group="0 0 0 114 1 1 11 0 5"),
                      packet(12, raw=0, basis="O", group="0 0 0 125 1 1 12 0 5")])
        display = self.reduce(rows, trace)[0]["display"]
        self.assertEqual((display["hardware_displays"], display["base"], display["unknown"]), (2, 3, 0))
        self.assertEqual(display["source_to_hardware"]["base"], 2)
        self.assertEqual(display["source_to_hardware"]["p50_ms"], 5)
        self.assertIsNotNone(display["displayed_base_fps"])
        self.assertEqual(display["complete_sdk_groups"], {})
        self.assertIsNone(display["pcl_ms"])
        filtered = trace.replace(" 0 5\n", " 0 6\n")
        self.assertNotEqual(trace, filtered)
        self.assertEqual(self.reduce(rows, filtered)[0]["display"], display)
        for stamp in ("1 2 10 0 5", "1 1 11 0 5"):
            conflict = self.reduce(rows, trace.replace("1 1 10 0 5", stamp))[0]["display"]
            mismatched = filtered.replace("1 1 10 0 6", stamp[:-1] + "6")
            self.assertEqual(self.reduce(rows, mismatched)[0]["display"], conflict)
            self.assertEqual((conflict["hardware_displays"], conflict["base"], conflict["unknown"]), (2, 2, 1))
            self.assertNotIn("source_to_hardware", conflict)
            self.assertIsNone(conflict["displayed_base_fps"])
        for bad in (trace.replace("1 1 10 0 5", "2 1 10 1 5"),
                    trace.replace("1 1 10 0 5", "1 0 10 0 5"),
                    trace.replace("1 1 10 0 5", "1 1 0 0 5"),
                    trace.replace("1 1 10 0 5", "1 1 10 0 7"),
                    filtered.replace("1 1 10 0 6", "2 1 10 1 6"),
                    filtered.replace("0 0 0 104", "7 1 1 104"),
                    trace.replace("0 0 0 104", "7 1 1 104"),
                    trace.replace("S 1 42 1", "S 1 42 1 7 91 90"),
                    trace.replace("S 1 42 1", "S 1 0 1"),
                    trace.replace("S 1 42 1", "U 1 42 1"),
                    trace.replace("B 0 0 H", "B 0 50 H")):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "writer receipt"):
                self.reduce(rows, bad)

    def test_reversed_auxiliary_os_clock_preserves_disjoint_role_observations(self):
        rows = session([frame(n) for n in range(10, 16)])
        # The first H whole refresh is at 105. Its secondary OS timestamp
        # 121 is later than the next O-only event at 115 in Present order.
        trace = wire([packet(10, "G", group="73 1 3 121"),
                      packet(11, "G", basis="O", group="73 2 3 115"),
                      packet(12, "B", group="73 3 3 126"),
                      packet(13, "G", basis="O", group="74 1 3 135"),
                      packet(14, "G", basis="O", group="74 2 3 145"),
                      packet(15, "B", group="74 3 3 156")])
        display = self.reduce(rows, trace)[0]["display"]
        self.assertFalse(display["available"])
        self.assertTrue(display["receipts_available"])
        self.assertEqual(display["reason"], "missing_or_inverted_display_clock")
        self.assertIsNone(display["cadence"])
        self.assertIsNone(display["displayed_base_fps"])
        self.assertIsNone(display["pcl_ms"])
        self.assertEqual(display["clock_check"], dict(basis="os", issues={"inversions": 1},
                                                    reversed_pairs={"HG->OG": 1}, max_reversal_ms=6))
        self.assertEqual(display["complete_sdk_groups"], {3: 2})
        self.assertEqual(display["complete_sdk_group_clocks"], {"HOH": 1, "OOH": 1})
        self.assertEqual(display["hardware_fps"], 40)
        whole, os_only = (display["clock_domains"][key] for key in ("hardware", "os_only"))
        self.assertEqual(whole["receipts"] + os_only["receipts"], 6)
        self.assertEqual(whole["by_role"]["base"]["receipts"], 2)
        self.assertAlmostEqual(whole["by_role"]["base"]["event_cadence"]["fps"], 1000 / 30)
        self.assertEqual(whole["by_role"]["generated"]["present_to_endpoint"]["mean_ms"], 2)
        self.assertEqual(os_only["by_role"]["generated"]["present_to_endpoint"]["n"], 3)
        self.assertEqual(os_only["by_role"]["generated"]["event_cadence"]["p95_ms"], 20)

    def test_timestamp_conflicts_are_not_reordered_or_filled(self):
        rows = session([frame(n) for n in range(10, 13)])
        for timestamp, issue in ((0, "missing"), (102, "before_present"), (127, "after_window"), (115, "ties")):
            trace = wire([packet(10, group=f"0 0 0 {timestamp}"), packet(11, basis="O"), packet(12)])
            display = self.reduce(rows, trace)[0]["display"]
            self.assertEqual(display["clock_check"]["issues"], {issue: 1})
            self.assertFalse(display["available"])
            self.assertEqual(display["clock_domains"]["hardware"]["event_cadence"]["fps"], 50)
        trace = wire([packet(10).replace("103 105 B", "103 119 B"), packet(11), packet(12)])
        display = self.reduce(rows, trace)[0]["display"]
        self.assertFalse(display["available"])
        whole = display["clock_domains"]["hardware"]
        self.assertEqual(whole["order_issues"], {"inversions": 1})
        self.assertIsNone(whole["by_role"]["base"]["event_cadence"]["fps"])
        self.assertEqual(whole["by_role"]["base"]["present_to_endpoint"]["n"], 3)

    def test_gaps_and_incomplete_sdk_batches(self):
        rows = session([frame(n) for n in range(10, 16)])
        trace = wire([packet(10), "NPM1 P 7 113 D 0 42 1\n",
                      packet(12, "G", group="123 1 2 124"), "NPM1 P 7 133 U 0 42 1\n",
                      packet(14, "B", group="123 2 2 144"), packet(15)])
        metrics = self.reduce(rows, trace)[0]["display"]
        self.assertEqual((metrics["discarded"], metrics["unresolved"], metrics["coverage_breaks"]), (1, 1, 1))
        self.assertEqual(metrics["cadence"]["intervals"], 2)
        self.assertEqual(metrics["cadence"]["p95_ms"], 20)
        self.assertEqual(metrics["complete_sdk_groups"], {})
        self.assertEqual(metrics["complete_sdk_group_clocks"], {})
        self.assertEqual(metrics["clock_domains"]["hardware"]["by_role"]["base"]["event_cadence"]["intervals"], 1)
        self.assertIsNone(metrics["displayed_base_fps"])

    def test_display_receipts_need_one_valid_timeline(self):
        rows = session([frame(10), frame(11)])
        for packets in ([packet(10, group="0 0 0 0"), packet(11, basis="O")],
                        [packet(10, basis="O"), packet(11, group="0 0 0 117")],
                        [packet(11), packet(10)], [packet(10), packet(10)]):
            self.assertFalse(self.reduce(rows, wire(packets))[0]["display"]["available"])
        trace = wire([packet(10, raw=3), packet(11, raw=999, group="9 1 1 114")])
        self.assertEqual(self.reduce(rows, trace)[0]["display"]["unknown"], 2)

    def test_unique_source_to_hardware_pair_keeps_unmarked_role_and_epoch_bounds(self):
        rows = session([frame(n, input_qpc=91) for n in range(10, 15)])
        # Native Present starts at either endpoint of its enclosing CPU call.
        # The whole refresh can follow that call, but cannot leave this epoch.
        trace = wire([packet(10, "U").replace("103 105 U", "103 112 U"),
                      packet(11, basis="O"), packet(12, "R"),
                      "NPM1 P 7 136 S 1 42 1\nNPM1 D 7 136 139 B 0 2 H 0 1 13 0 0 0 137\n",
                      packet(14, "U").replace("143 145 U", "143 149 U")])
        display = self.reduce(rows, trace)[0]["display"]
        linked = display["source_to_hardware"]
        self.assertEqual((linked["n"], linked["base"], linked["unknown"]), (2, 1, 1))
        self.assertEqual((linked["p50_ms"], linked["p95_ms"]), (10.5, 12))
        self.assertIsNone(display["pcl_ms"])
        self.assertIsNone(display["displayed_base_fps"])
        self.assertNotIn("source_to_hardware", self.reduce(rows, wire([packet(10, basis="O")]))[0]["display"])

    def test_ambiguous_or_asynchronous_output_never_matches_by_chance(self):
        rows = session([frame(n) for n in range(10, 13)])
        for other in (packet(11, "G"), packet(11, "B", group="8 2 2 114"),
                      packet(11, "U", raw=50), packet(11, "U", raw=0, group="0 0 0 114 1 3 5 0 4"),
                      packet(11, window=0), packet(11, chain=8),
                      packet(11).replace("0 1 11 ", "0 1 10 "),
                      packet(11).replace(" 113 ", " 110 "),
                      "NPM1 P 7 104 D 0 42 1\n",
                      "NPM1 P 7 113 S 2 42 1\nNPM1 D 7 113 114 B 0 2 H 0 1 11\n"
                      "NPM1 D 7 113 115 R 0 3 H 0 1 12\n"):
            with self.subTest(other=other):
                display = self.reduce(rows, wire([packet(10, "U"), other]), chain=7)[0]["display"]
                self.assertNotIn("source_to_hardware", display)
        # Both source calls include this exact tick. There is no unique owner.
        rows = session([frame(10, presented_qpc=113), frame(11, acquired_qpc=113)])
        self.assertNotIn("source_to_hardware", self.reduce(rows, wire([packet(11)]))[0]["display"])

    def test_source_pairing_never_crosses_sessions_edits_or_generated_epochs(self):
        rows = session([frame(10), frame(11), frame(12, editing=True), frame(13, display_epoch=2),
                        frame(14, display_epoch=2)])
        trace = wire([packet(10), packet(11, "G"), packet(12), packet(13, "U"), packet(14, "U")])
        display = self.reduce(rows, trace)[0]["display"]
        self.assertEqual(display["source_to_hardware"]["unknown"], 2)
        self.assertEqual(display["source_to_hardware"]["base"], 0)
        other = session([frame(13)], header=dict(HEADER, session_qpc=95, generation=2))
        ambiguous = self.reduce(rows + other, trace, generation=1)[0]["display"]
        self.assertNotIn("source_to_hardware", ambiguous)
        other[0]["output_window"] = 1234
        distinct = self.reduce(rows + other, trace, generation=1)[0]["display"]
        self.assertEqual(distinct["source_to_hardware"], display["source_to_hardware"])
        repeated = session([frame(10), frame(11, redraw=True), frame(12, sequence=10)])
        two = wire([packet(10, "U"), packet(12, "U")])
        self.assertNotIn("source_to_hardware", self.reduce(repeated, two)[0]["display"])
        hidden = session([frame(10, visible=False, presented_qpc=114), frame(11, acquired_qpc=113)])
        self.assertNotIn("source_to_hardware", self.reduce(hidden, wire([packet(11)]))[0]["display"])

    def test_summary_pairs_show_values_and_missing_measurements(self):
        import bridge_summary

        rows = session([frame(10), frame(11)])
        outputs = []
        for basis in ("H", "O"):
            packets = [packet(n, "U", basis=basis) for n in (10, 11)]
            display = bridge_summary.display(self.reduce(rows, wire(packets))[0]["display"])
            outputs.append(dict(label=basis, kind="pipeline", capture=True, issues=[], pcl=None,
                                accepted={}, display=display))
        self.assertEqual(outputs[0]["display"]["source_to_hardware"]["unknown"], 2)
        self.assertNotIn("source_to_hardware", outputs[1]["display"])
        text = bridge_summary.markdown(outputs)
        self.assertIn("源采集到 H", text)
        self.assertIn("5.00 / 5.00 | 0 / 2 |", text)
        self.assertIn("— / — | — / — |", text)

    def test_wrong_pid_clock_window_and_chain_collisions(self):
        rows = session([frame(10), frame(11)])
        for trace in (wire([packet(10)], pid=10), wire([packet(10)], hz=2000),
                      wire([packet(10, window=41)]), wire([packet(10), packet(11, window=50)])):
            self.assertFalse(self.reduce(rows, trace)[0]["display"]["available"])
        both = wire([packet(10), packet(10, chain=8), packet(11)])
        self.assertEqual(self.reduce(rows, both)[0]["display"]["reason"], "ambiguous_output_chain")
        self.assertFalse(self.reduce(rows, both)[0]["display"]["receipts_available"])
        self.assertEqual(self.reduce(rows, both, chain=7)[0]["display"]["displayed"], 2)
        self.assertFalse(self.reduce(rows, both, both, chain=7)[0]["display"]["available"])

    def test_interleaved_process_generations_and_incomplete_data(self):
        first = session([frame(10), frame(11)])
        next_run = session([frame(50), frame(51)], header=dict(HEADER, generation=2, session_qpc=450))
        mixed = first[:2] + next_run + first[2:]
        trace = wire([packet(10), packet(11), packet(50, chain=8), packet(51, chain=8)])
        self.assertEqual([s["display"]["chain"] for s in self.reduce(mixed, trace)], [7, 8])
        self.assertEqual(self.reduce(mixed, trace, generation=2)[0]["display"]["chain"], 8)
        for bad in (first[:-1], session([frame(10)], dropped=1), session([frame(10, acquired_qpc=9)])):
            self.assertFalse(self.reduce(bad, trace)[0]["display"]["available"])
        self.assertFalse(self.reduce(first, trace.replace("STATUS ended", "STATUS lost"))[0]["display"]["available"])
        with self.assertRaisesRegex(ValueError, "unpaired"):
            self.reduce(first, wire(["NPM1 P 7 103 S 1 42 1\n"]))
        with self.assertRaisesRegex(ValueError, "duplicate"):
            self.reduce(first + first)

    def test_validity_bits_memory_and_counter_cut(self):
        samples = [dict(type="memory", qpc=t, end_qpc=t+2, busy=i, submitted=i*2, replaced=6-i,
                        source=dict(valid=2, largest_free_bytes=1024-i, private_commit_bytes=40),
                        processor=dict(valid=1, private_commit_bytes=10+i),
                        source_gpu=dict(valid=1, local_usage=i, nonlocal_usage=99),
                        processor_gpu=dict(valid=2, nonlocal_budget=44)) for i, t in enumerate((101, 121, 141))]
        data, = self.reduce(session([frame(10)], samples), start_qpc=100, end_qpc=140)
        resources = data["resources"]
        self.assertEqual(resources["n"], 2)
        self.assertEqual(resources["counters"]["busy"], 1)
        self.assertIsNone(resources["counters"]["replaced"])
        self.assertEqual(resources["source"]["largest_free_bytes"]["min"], 1023)
        self.assertIsNone(resources["source"]["private_commit_bytes"])
        self.assertEqual(resources["processor"]["private_commit_bytes"]["max"], 11)
        self.assertEqual(resources["source_gpu"]["local_usage"]["min"], 0)
        self.assertIsNone(resources["source_gpu"]["nonlocal_usage"])
        self.assertEqual(resources["processor_gpu"]["nonlocal_budget"]["last"], 44)

    def test_older_logs_retain_copy_timing_only(self):
        rows = session([frame(10), frame(11)])
        trace = wire([packet(10), packet(11)])
        del rows[1]["present_result"]
        self.assertEqual(self.reduce(rows, trace)[0]["display"]["reason"], "missing_present_result")
        del rows[1]["display_epoch"]
        self.assertEqual(self.reduce(rows, trace)[0]["display"]["reason"], "missing_display_epoch")
        del rows[0]["output_window"]
        data, = self.reduce(rows, trace)
        self.assertEqual(data["timings"]["gpu_copy"]["n"], 2)
        self.assertEqual(data["display"]["reason"], "missing_window_identity")
        self.assertEqual(data["output_intervals"], [])


if __name__ == "__main__":
    unittest.main()
