"""Offline carrier capture checks. No real game, windows, process queries or ETW session."""

from contextlib import ExitStack
import ctypes as ct
from io import StringIO
import json
import os
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch
import uuid

import carrier_capture as capture
from bridge_metrics import Packet, Receipt
from project_temp import project_temporary_directory
from test_bridge_metrics import HEADER, frame, handoff, packet, session, wire
from test_reflex_timing import carrier_trace, CARRIER


def xml_trace(lost=0, extra=(), host_fields=None):
    frames, events, pcl = carrier_trace()
    if host_fields:
        events[0]["properties"].update(host_fields)
    packets = []
    for i, f in enumerate(frames):
        display = Receipt(f["screen_corrected"], 0, True, "B" if i == 2 else "G", (1, 2), 41, i + 1, 3)
        packets.append(Packet(f["swapchain"], f["native"], "S", CARRIER["output_window"], [display]))
        for code, qpc, fields in ((42, f["native"], dict(pIDXGISwapChain="0x18", Flags=512)),
                                  (43, f["dxgi_end"], dict(Result=0))):
            events.append(dict(pid=123, tid=f["tid"], qpc=qpc, id=code, name="Present", properties=fields))
    header = dict(pid=0, tid=0, qpc=0, name="Header", properties=dict(
        PerfFreq=1000, ReservedFlags=1, StartTime=1, EndTime=2, EventsLost=lost, BuffersLost=0, SessionNameString="test"))
    xml = ['<Events xmlns="http://schemas.microsoft.com/win/2004/08/events/event">']
    for e in [header, *events, *pcl, *extra, dict(pcl[0], pid=999)]:
        provider = (capture.fg_timing.ETW_TRACE_PROVIDER if e is header else capture.PCL if e["name"].startswith("PCL")
                    else capture.fg_timing.DXGI_PROVIDER if "id" in e else capture.fg_timing.VFG_PROVIDER)
        fields = "".join(f'<Data Name="{key}">{value}</Data>' for key, value in e["properties"].items())
        xml.append(f'<Event><System><Provider Guid="{provider}"/><EventID>{e.get("id", 0)}</EventID><Opcode>0</Opcode>'
                   f'<TimeCreated RawTime="{e["qpc"]}"/><Execution ProcessID="{e["pid"]}" ThreadID="{e["tid"]}"/>'
                   f'</System><EventData>{fields}</EventData><RenderingInfo><Task>{e["name"]}</Task></RenderingInfo></Event>')
    return StringIO("".join(xml) + "</Events>"), packets


class CaptureTests(unittest.TestCase):
    def setUp(self):
        temp = project_temporary_directory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.stream = self.root / "NR-Nexus-Bridge.jsonl"
        self.exe = self.root / "nexus-carrier.exe"
        self.npm = self.root / "nexus-presentmon.exe"
        self.exe.touch()
        self.npm.touch()
        self.args = SimpleNamespace(source_pid=10, source_created=123, carrier=self.exe, jsonl=self.stream,
                                    output=self.root / "sample", presentmon=self.npm, dev="off", reflex=False,
                                    seconds=.1, timeout=2, warmup_frames=2, generation=1)
        self.feed = capture.Feed(self.stream, 10, 1, 11, 1000)
        self.rows = session([frame(i) for i in range(2, 16)])
        metrics = patch.object(capture.desktop, "process_metrics", return_value=dict(created=999))
        self.addCleanup(metrics.stop)
        metrics.start()

    def append(self, rows):
        with self.stream.open("a", encoding="utf-8") as writer:
            for row in rows:
                writer.write(json.dumps(row) + "\n")

    def test_partial_line_append_generation_and_stale_input(self):
        self.append([dict(HEADER, source_pid=99), dict(HEADER, generation=2), *self.rows[:2]])
        with self.stream.open("a", encoding="utf-8") as writer:
            writer.write(json.dumps(self.rows[2]))
        self.feed.poll()
        self.assertEqual(len(self.feed.frames), 1)
        with self.stream.open("a", encoding="utf-8") as writer:
            writer.write("\n")
        self.feed.poll()
        self.assertEqual([r["sequence"] for r in self.feed.select(19, 37)], [2, 3])
        self.stream.write_bytes(b"")
        with self.assertRaisesRegex(RuntimeError, "truncated"):
            self.feed.poll()

    def test_historical_output_during_startup_is_not_a_measured_rebuild(self):
        feed = self.feed
        feed.start = 99
        source, created, visible = handoff()
        rows = session([frame(6), source, created, visible, frame(9, display_epoch=3, visible=False),
                        frame(10, display_epoch=4), frame(11, display_epoch=4)])
        with patch.object(capture, "clock", return_value=120):
            for item in rows[:-1]:
                feed.add(item)
        self.assertTrue(feed.warmup_ready(2))
        self.assertEqual((feed.epoch, [f["sequence"] for f in feed.frames]), (4, [10, 11]))
        feed.locked = True
        with self.assertRaises(ValueError):
            feed.add(dict(source, qpc=121, sequence=12, display_epoch=5))

    def test_warmup_requires_valid_complete_output_handoff_and_fresh_frames(self):
        feed = self.feed
        for row in self.rows[:3]:
            feed.add(row)
        source, created, visible = handoff()
        with patch.object(capture, "clock", return_value=105):
            for invalid in (dict(source, qpc=106), dict(source, output_window=10),
                            dict(source, display_epoch=1), dict(source, hr=-1), created):
                with self.assertRaises(ValueError):
                    feed.add(invalid)
            feed.add(source)
            with self.assertRaises(ValueError):
                feed.add(visible)
            feed.add(created)
            feed.add(self.rows[2])
            self.assertFalse(feed.warmup_ready(1))
            feed.add(visible)
            with self.assertRaises(ValueError):
                feed.add(dict(self.rows[7], display_epoch=4))
            feed.add(dict(self.rows[9], display_epoch=4))
            self.assertTrue(feed.warmup_ready(1))

    def test_identity_and_display_boundaries_abort_locked_capture(self):
        self.feed.add(self.rows[0])
        self.feed.add(self.rows[1])
        self.feed.locked = True
        for bad in (dict(HEADER, generation=2), self.rows[-1], dict(self.rows[-1], final=False, records_dropped=1),
                    *[dict(self.rows[2], **changes) for changes in (
                        dict(editing=True), dict(visible=False), dict(redraw=True), dict(display_epoch=3),
                        dict(present_result=1), dict(present_result=None), dict(source_qpc=60),
                        dict(source_pid=11), dict(generation=2), dict(session_qpc=1))]):
            with self.subTest(bad=bad), self.assertRaises((ValueError, RuntimeError)):
                self.feed.add(bad)
        for key in ("processor_pid", "source_window", "output_window", "session_qpc"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                capture.Feed(self.stream, 10, 1, 11, 1000).add(dict(HEADER, **{key: 0}))

    def test_observe_rebind_requires_same_lifetime_and_two_sided_boundary(self):
        feed = self.feed
        for row in self.rows[:3]:
            feed.add(row)
        feed.locked = True
        event = dict(HEADER, type="output", display_epoch=3, sequence=7, qpc=69, hr=0, flags=7)
        with self.assertRaises(ValueError):
            feed.add(event)
        feed.observation = dict(output_rebinds=[], hot_settings=[])
        feed.add(dict(self.rows[3], display_epoch=2))  # Negotiation before the capture clock starts.
        feed.observation.update(start_qpc=50)
        feed.observation_end = 155
        feed.add(dict(self.rows[4], display_epoch=2))
        with patch.object(capture, "clock", return_value=80):
            with self.assertRaises(RuntimeError):
                feed.add(event)
            feed.observation["hot_settings"].append(dict(sent_qpc=55, request_id="a"))
            for bad in (dict(source_pid=11), dict(processor_pid=89), dict(generation=2), dict(session_qpc=9),
                        dict(source_window=55), dict(output_window=99), dict(display_epoch=4), dict(flags=2**32),
                        dict(hr=-1), dict(qpc=81), dict(qpc=56), dict(sequence=5)):
                with self.subTest(bad=bad), self.assertRaises((ValueError, RuntimeError)):
                    feed.add(dict(event, **bad))
            feed.add(event)
            with self.assertRaises(RuntimeError):
                feed.add(event)
        feed.add(dict(self.rows[7], display_epoch=3))  # The first new frame can skip a sequence.
        feed.add(dict(self.rows[5], display_epoch=2))  # A retired old GPU slot arrived late.
        self.assertEqual([f["sequence"] for f in feed.select(50, 100)], [5, 6, 8])
        for bad in (dict(self.rows[6], display_epoch=2), dict(self.rows[5], display_epoch=3),
                    dict(self.rows[6], display_epoch=4), dict(self.rows[7], display_epoch=3, visible=False)):
            with self.assertRaises(RuntimeError):
                feed.add(bad)

    def observed_feed(self):
        feed = self.feed
        for row in self.rows[:5]:
            feed.add(row)
        feed.locked = True
        event = dict(sent_qpc=53, request_id="a", sent_epoch=1, readback_qpc=56,
                     receipt=dict(ok=True, id="a", status="applied"))
        feed.observation = dict(start_qpc=20, end_qpc=140, display_epoch=1, session=HEADER,
                                hot_settings=[event], output_rebinds=[])
        feed.observation_end = 140
        return feed

    @patch.object(capture, "clock", return_value=126)
    def test_source_handoff_binds_delayed_hidden_frame_and_both_visible_epochs(self, _):
        feed = self.observed_feed()
        source, created, visible = handoff()
        feed.add(source)
        with self.assertRaises(RuntimeError):
            feed.add(dict(self.rows[6], display_epoch=2, visible=False))
        feed.add(created)
        with self.assertRaises(RuntimeError):
            feed.select(20, 140)
        feed.add(visible)
        for i in range(10, 14):
            feed.add(dict(self.rows[i - 1], display_epoch=4))
        with self.assertRaises(ValueError):
            feed.select(20, 140)
        with self.assertRaises(RuntimeError):
            feed.add(dict(self.rows[8], display_epoch=3))
        feed.add(dict(self.rows[8], display_epoch=3, visible=False))
        feed.add(self.rows[5])  # The old slot retires after the new one.
        rows = feed.select(20, 140)
        self.assertEqual([f["sequence"] for f in rows], [2, 3, 4, 5, 6, 10, 11, 12, 13])
        trace = self.root / "sample.npm1"
        trace.write_text(wire(packet(i, chain=8 if i == 9 else 7) for i in range(2, 15)))
        capture.output_segments(trace, feed.observation, rows)
        parts = feed.observation["presentmon"]["segments"]
        self.assertEqual([part["display_epoch"] for part in parts], [1, 4])
        self.assertEqual([part["chain"] for part in parts], [7, 7])
        self.assertEqual([part["displayed"] for part in parts], [5, 4])
        self.assertEqual(feed.observation["output_handoffs"][0]["hidden_frames"], 1)
        self.assertFalse(any(67 < i["end_qpc"] <= 98 for i in feed.observation["hot_intervals"]))
        trace.write_text(wire(packet(i) for i in range(2, 14)))
        with self.assertRaisesRegex(RuntimeError, "final visible"):
            capture.output_segments(trace, feed.observation, rows)

    def test_hidden_output_requires_a_timely_source_receipt_and_continuous_foreground(self):
        feed = self.observed_feed()
        source, created, visible = handoff()
        with patch.object(capture, "clock", return_value=70), patch.object(capture.time, "sleep"), \
                patch.object(capture, "window_state", return_value=False):
            with self.assertRaises(RuntimeError):
                capture.check_windows({}, {})
            with patch.object(feed, "poll", side_effect=lambda: feed.add(source)):
                capture.check_windows({}, {}, feed)
        self.assertEqual(feed.observation["output_rebinds"][0]["first_hidden_window_qpc"], 70)
        with patch.object(capture, "window_state", side_effect=RuntimeError("foreground")), \
                self.assertRaisesRegex(RuntimeError, "foreground"):
            capture.check_windows({}, {}, feed)
        with patch.object(capture, "clock", return_value=110):
            feed.add(created)
            feed.add(visible)
            with patch.object(capture, "window_state", return_value=False), patch.object(capture.time, "sleep"), \
                    patch.object(capture.time, "monotonic", side_effect=[0, 0, .16]), \
                    self.assertRaisesRegex(RuntimeError, "visibility"):
                capture.check_windows({}, {}, feed)

    @patch.object(capture, "clock", return_value=126)
    def test_protected_rebuild_after_readback_requires_a_current_phased_request(self, _):
        feed = self.observed_feed()
        feed.observation["hot_settings_sha256"] = "a" * 64
        source, created, visible = handoff()
        with self.assertRaisesRegex(RuntimeError, "phased"):
            feed.add({k: v for k, v in source.items() if k != "phase"})
        with self.assertRaisesRegex(RuntimeError, "Unscheduled"):
            feed.add(dict(source, qpc=18))
        receipt = feed.observation["hot_settings"][0]["receipt"]
        receipt["status"] = "unchanged"
        with self.assertRaisesRegex(RuntimeError, "matching applied"):
            feed.add(source)
        receipt["status"] = "applied"
        for edge in (source, created, visible):
            feed.add(edge)
        self.assertEqual(feed.epoch, 4)
        feed.add(dict(self.rows[9], display_epoch=4))
        with self.assertRaisesRegex(RuntimeError, "matching applied"):
            feed.add(dict(source, sequence=11, qpc=109, display_epoch=5))

    def test_handoff_never_permits_another_mutation_or_a_hidden_source(self):
        feed = self.observed_feed()
        source, output = dict(hwnd=41), dict(hwnd=42)
        with patch.object(capture, "clock", return_value=70):
            feed.add(handoff()[0])
        command = dict(key="NeuralUplift", value=True, offset_ms=10)
        report = dict(source=source, output=dict(output, pid=20, created=124), hot_settings=[command], start_qpc=100)
        child = Mock()
        child.poll.return_value = None
        with patch.object(capture, "Client") as client, patch.object(capture, "clock", return_value=1300), \
                patch.object(capture, "window_state", return_value=False):
            schedule = capture.HotSchedule(report, feed, child, 2000)
            self.assertGreater(schedule.step(1300), 1300)
            client.return_value.set.assert_not_called()
            with self.assertRaisesRegex(RuntimeError, "before mutation"):
                schedule.journal("dev_control_request", request=dict(op="set", id="late"))
        with patch.object(capture.desktop, "window_alive", return_value=True), patch.object(capture.desktop, "u") as u:
            u.IsIconic.return_value = False
            u.IsWindowVisible.return_value = False
            with self.assertRaisesRegex(RuntimeError, "Source window"):
                capture.check_windows(source, output, feed)
            u.IsWindowVisible.return_value = True
            u.GetForegroundWindow.return_value = 55
            u.GetAncestor.return_value = 41
            with self.assertRaisesRegex(RuntimeError, "foreground"):
                capture.check_windows(source, output, feed)
            u.IsIconic.side_effect = lambda hwnd: hwnd == 42
            with self.assertRaisesRegex(RuntimeError, "minimized"):
                capture.check_windows(source, output, feed)

    def test_source_drain_is_bounded_to_the_last_transition_and_does_not_extend_measurement(self):
        feed = self.observed_feed()
        report = dict(session=dict(HEADER, api=0xb000), output_handoffs=[dict(visible_qpc=98)],
                      source={}, output={}, end_qpc=1200)
        child = Mock()
        child.poll.return_value = None
        with patch.object(capture, "check_windows") as check, patch.object(capture.time, "sleep") as sleep, \
                patch.object(capture, "clock", side_effect=[2000, 2310, 2348]):
            capture.drain_source_tail(report, child, feed)
        self.assertEqual(sleep.call_count, 2)
        self.assertEqual(check.call_count, 2)
        self.assertEqual(report["end_qpc"], 1200)

    def test_rebind_segments_reject_unannounced_routes_and_omit_missing_scans(self):
        report = dict(start_qpc=20, end_qpc=120, session=HEADER, display_epoch=1, hot_settings=[],
                      output_rebinds=[dict(qpc=70)])
        rows = [frame(i, display_epoch=1 if i < 7 else 2) for i in range(2, 12)]
        trace = self.root / "segmented.npm1"
        for chain in (7, 8):
            trace.write_text(wire(packet(i, chain=7 if i < 7 else chain) for i in range(2, 12)))
            capture.output_segments(trace, report, rows)
            first, second = report["presentmon"]["segments"]
            self.assertEqual((first["chain"], second["chain"]), (7, chain))
            self.assertEqual((first["displayed"], second["displayed"]), (5, 5))
            self.assertFalse(first["tail_observed"])
            self.assertEqual([s["display_epoch"] for s in report["hot_intervals"]], [1, 2])
        trace.write_text(wire(packet(i) for i in range(2, 7)))
        capture.output_segments(trace, report, rows)
        self.assertFalse(report["presentmon"]["available"])
        self.assertNotIn("displayed", report["presentmon"]["segments"][1])
        trace.write_text(wire(packet(i, chain=7 if i < 8 else 8) for i in range(2, 12)))
        with self.assertRaisesRegex(RuntimeError, "route change"):
            capture.output_segments(trace, report, rows)

    def test_portal_warmup_replays_short_visible_epochs_before_lock(self):
        def sample(sequence, qpc, epoch, **changes):
            times = dict(source_qpc=qpc - 6, source_submitted_qpc=qpc - 5, acquired_qpc=qpc - 4,
                         submitted_qpc=qpc - 3, presented_qpc=qpc)
            return dict(self.rows[1], sequence=sequence, display_epoch=epoch, **times, **changes)

        # Synthetic QPC and IDs. The longer pre-stall epoch in the Vulkan
        # replay had 74 frames over 2.164 s, despite the 30-frame threshold.
        for early, duration, stable in ((74, 2164, 118), (3, 87, 126)):
            feed = capture.Feed(self.stream, 10, 1, 11, 1000, stable_seconds=3)
            feed.add(HEADER)
            for n in range(early):
                row = sample(n+1, 100 + n * duration // (early-1), 4)
                feed.add(row)
                self.assertFalse(feed.warmup_ready(30))
            self.assertEqual(feed.visible_span(), duration)
            feed.add(sample(early+1, 2600, 5, visible=False))
            self.assertEqual(feed.visible_span(), 0)
            for n in range(stable - 1):
                feed.add(sample(early+2+n, 2700 + n * 2999 // (stable-2), 6))
            self.assertEqual(feed.visible_span(), 2999)
            self.assertFalse(feed.warmup_ready(30))
            feed.add(sample(early+stable+1, 5700, 6))
            self.assertTrue(feed.warmup_ready(30))
            self.assertEqual(feed.epoch, 6)
            self.assertFalse(feed.warmup_ready(stable+1))
            feed.locked = True
            with self.assertRaisesRegex(RuntimeError, "hidden"):
                feed.add(sample(early+stable+2, 5730, 7, visible=False))

    def test_extended_warmup_never_counts_invalid_or_unusable_prelock_rows(self):
        for change in (dict(present_result=1), dict(redraw=True), dict(editing=True), dict(acquired_qpc=None)):
            feed = capture.Feed(self.stream, 10, 1, 11, 1000, stable_seconds=3)
            for row in session([frame(10), frame(11, **change), frame(311)])[:-1]:
                feed.add(row)
            self.assertFalse(feed.warmup_ready(2))
        # Retirement order can be inverted within the same epoch.
        for row in session([frame(310), frame(10)])[:-1]:
            feed.add(row)
        self.assertTrue(feed.warmup_ready(2))
        self.assertEqual(feed.visible_span(), 3000)

    def test_startup_checks_creation_image_parent_and_command(self):
        with ExitStack() as stack:
            stack.enter_context(patch.object(capture.desktop, "process_path", return_value=str(self.exe)))
            stack.enter_context(patch.object(capture.desktop, "retain_process_lifetime", return_value=lambda: (124, 0)))
            with self.assertRaisesRegex(RuntimeError, "creation time"):
                capture.owner(stack, 20, created=123)
            with self.assertRaisesRegex(RuntimeError, "process image"):
                capture.owner(stack, 20, path=self.npm)
            self.append(self.rows[:3])
            source = dict(pid=10, created=123)
            launch = dict(ProcessId=20, ExecutablePath=str(self.exe), ParentProcessId=10,
                          CommandLine=f'"{self.exe}" --session 12')
            for change in (dict(ParentProcessId=4), dict(CommandLine="wrong"), dict(ExecutablePath=str(self.npm))):
                with patch.object(capture.runner, "process_inventory", return_value=[dict(launch, **change)]):
                    with self.assertRaisesRegex(RuntimeError, "launch or parent"):
                        capture.bind(stack, source, self.feed, self.exe, 2, capture.time.monotonic() + 2)

    def test_collector_closes_own_stdin_and_retires_only_its_session_on_failure(self):
        child = Mock(pid=55)
        child.poll.return_value = None
        with patch.object(capture.subprocess, "Popen", return_value=child) as spawn, \
                patch.object(capture, "retire_logger") as retire:
            with self.assertRaises(TimeoutError):
                with capture.collector(self.npm, dict(pid=20), 1000, self.root, 0, True):
                    self.fail("must not start")
            child.stdin.close.assert_called_once()
            child.wait.assert_called_once()
            child.kill.assert_not_called()
            pid, helper, token = retire.call_args.args
            self.assertEqual((pid, helper), (20, 55))
            self.assertEqual(spawn.call_args.args[0][1:], ["--pid", "20", "--session-id", "{" + str(token) + "}", "--pcl"])

    def test_dual_monitor_inputs_and_source_hello_are_pinned(self):
        config = dict(NR_NEXUS_OBSERVE_SOURCE="1", NR_NEXUS_DUAL_PRESENTMON=str(self.npm),
                      NR_NEXUS_DUAL_PRESENTMON_SHA256=capture.runner.sha(self.npm))
        with patch.dict(capture.os.environ, config):
            self.assertEqual(capture.select_monitor(self.exe, False), (self.exe, None))
            self.assertEqual(capture.select_monitor(self.exe, True), (self.npm, capture.runner.sha(self.npm)))
            with patch.dict(capture.os.environ, NR_NEXUS_DUAL_PRESENTMON_SHA256="0" * 64), \
                    self.assertRaisesRegex(ValueError, "changed"):
                capture.select_monitor(self.exe, True)
        work = self.root / "work"
        work.mkdir()
        source = dict(path=str(work / "source-10.npm1"), pid=10, monitor_sha256=capture.runner.sha(self.npm))
        child = Mock(pid=55, returncode=0)
        child.poll.return_value = None

        def start(command, **kwargs):
            kwargs["stdout"].write(wire([]).encode())
            kwargs["stdout"].flush()
            Path(source["path"]).write_text(wire([], pid=20))
            return child

        with patch.object(capture.subprocess, "Popen", side_effect=start) as spawn, \
                patch.object(capture, "retire_logger") as retire, self.assertRaisesRegex(RuntimeError, "source PresentMon"):
            with capture.collector(self.npm, dict(pid=20), 1000, self.root, 0, False, source=source):
                self.fail("Wrong PID must not reach capture")
        spawn.assert_called_once()
        retire.assert_called_once()

    def test_direct_primary_monitor_is_separate_from_dual_pid(self):
        work = self.root / "work"
        work.mkdir()
        output = dict(pid=20, created=1234, hwnd=90, path=str(self.root.parent / "source_app.exe"))
        source = dict(output, path=str(work / "source-20.npm1"), monitor_sha256=capture.runner.sha(self.npm))
        for primary, changes in ((False, {}), (True, dict(pid=10)), (True, dict(hwnd=9)), (True, dict(created=7))):
            with self.subTest(primary=primary, changes=changes), self.assertRaises(ValueError):
                with capture.collector(self.npm, output, 1000, self.root, 0, False,
                                       source=dict(source, **changes), source_primary=primary):
                    self.fail("Unbound side stream")

        def start(command, **kwargs):
            self.assertIn("--source-primary", command)
            self.assertNotIn("--source-pid", command)
            kwargs["stdout"].write(wire([], pid=20).encode())
            kwargs["stdout"].flush()
            Path(source["path"]).write_text(wire([], pid=20))
            child = Mock(pid=55, returncode=0)
            child.poll.return_value = None
            return child

        with patch.object(capture.subprocess, "Popen", side_effect=start) as spawn, \
                patch.object(capture, "retire_logger") as retire:
            with capture.collector(self.npm, output, 1000, self.root, 0, False,
                                   source=source, source_primary=True):
                self.assertTrue(capture.read(self.root / "collector.json")["source_primary"])
        spawn.assert_called_once()
        retire.assert_called_once()

    def test_session_cleanup_never_stops_a_reused_or_unavailable_logger(self):
        token = uuid.uuid4()
        for query, guid, expected in ((0, token, [0, 1]), (4201, token, [0]), (5, token, [0]), (0, uuid.uuid4(), [0])):
            with self.subTest(query=query, guid=guid), patch.object(capture.ct, "WinDLL") as dll:
                def call(handle, name, properties, action):
                    self.assertEqual((handle, name), (0, f"NRNexus.PM.20.55.{{{str(token).upper()}}}"))
                    properties._obj.guid[:] = guid.bytes_le
                    return query if not action else 0

                control = dll.return_value.ControlTraceW
                control.side_effect = call
                if query == 5 or guid != token:
                    with self.assertRaises(RuntimeError):
                        capture.retire_logger(20, 55, token)
                else:
                    capture.retire_logger(20, 55, token)
                self.assertEqual([args[3] for args, _ in control.call_args_list], expected)

    def test_dev_is_status_only_and_optional_does_not_hide_protocol_failure(self):
        with patch.object(capture, "Client") as client:
            output = dict(pid=20, created=124)
            client.return_value.status.return_value = dict(ok=True, state=dict(available=True, evaluated=3,
                output_framerate=dict(observed_multiplier=2.91), nvidia_vfg=dict(generated_presents_accepted=120)))
            carrier = dict(size_confirmed=True, accepted_ns=5170000, window=44, generation=3, display_epoch=2, sequence=91)
            client.return_value.sr_output_marker.side_effect = [
                dict(ok=True, video_sr=dict(accepted=4), present_sr=dict(accepted=7, carrier=carrier),
                     sr=dict(successes=5), driver=dict(available=True), settings=dict(NRDLSSSRGlobalRatio=6667)),
                dict(ok=True, hdr=dict(accepted=12))]
            scene = dict(requested=dict(NRUnifiedDLSSSR=0), outputs=[
                dict(generation=3, sequence=91, consumers=dict(
                    nr=dict(count=24, sequence=91, recent=True, motion="nvof", depth="game"),
                    fg=dict(count=4, sequence=10, recent=False, motion="amd", depth="plane")))])
            client.return_value.scene_feed.return_value = dict(ok=True, scene_feed=scene)
            result = capture.status(output, "required")
            client.assert_called_once_with(20, 124, timeout=1)
            self.assertEqual(result["scene_feed"], scene)
            self.assertTrue(result["observations"]["scene_feed"]["ok"])
            self.assertTrue(result["available"])
            self.assertEqual((result["video_sr"]["accepted"], result["sr"]["successes"],
                              result["hdr"]["accepted"], result["driver"]["available"]), (4, 5, 12, True))
            self.assertEqual(result["present_sr"]["accepted"], 7)
            self.assertEqual(result["sr_settings"]["NRDLSSSRGlobalRatio"], 6667)
            self.assertEqual(result["present_sr"]["carrier"], carrier)
            self.assertEqual(result["fg"]["output_framerate"]["observed_multiplier"], 2.91)
            self.assertEqual([(name, args) for name, args, _ in client.return_value.method_calls], [
                ("status", ()), ("sr_output_marker", ("status",)), ("sr_output_marker", ("hdr_status",)),
                ("scene_feed", ("read",))])
            client.return_value.sr_output_marker.side_effect = [dict(ok=True, video_sr={"accepted": 3}), dict(ok=True)]
            client.return_value.scene_feed.return_value = dict(ok=False, code="unknown_operation")
            legacy = capture.status(output, "required")
            self.assertEqual(legacy["video_sr"]["accepted"], 3)
            self.assertIsNone(legacy["present_sr"])
            self.assertNotIn("sr_settings", legacy)
            self.assertNotIn("scene_feed", legacy)
            self.assertEqual(legacy["observations"]["scene_feed"]["code"], "unknown_operation")
            client.return_value.status.side_effect = TimeoutError()
            self.assertFalse(capture.status(output, "optional")["available"])
            with self.assertRaises(TimeoutError):
                capture.status(output, "required")
            client.return_value.status.side_effect = capture.ProtocolError()
            with self.assertRaises(capture.ProtocolError):
                capture.status(output, "optional")

    def test_scene_feed_is_optional_and_preserves_process_checks(self):
        output = dict(pid=20, created=124)
        with patch.object(capture, "Client") as client:
            self.assertIsNone(capture.status(output, "off"))
            client.assert_not_called()
            api = client.return_value
            api.status.return_value = dict(ok=True, state=dict(available=True))
            api.sr_output_marker.return_value = dict(ok=True)
            api.scene_feed.side_effect = [TimeoutError("late"), dict(ok=True), capture.ProtocolError()]
            for reason in ("late", "missing_scene_feed"):
                result = capture.status(output, "required")
                self.assertTrue(result["available"])
                self.assertNotIn("scene_feed", result)
                observation = result["observations"]["scene_feed"]
                self.assertFalse(observation["ok"])
                self.assertEqual(observation["reason"], reason)
            with self.assertRaises(capture.ProtocolError):
                capture.status(output, "optional")

    def test_streamline_model_identity_and_fresh_sdk_group(self):
        for model, name in enumerate(("DLSS-G", "XeSS-FG", "NVIDIA VFG", "Frayxel-FG")):
            settings = dict(NRIndependentFG=1, NRIndependentFGBackend=3, NRDLSSMFGModel=model)
            event = dict(key="NRDLSSMFGModel", value=model, sent_epoch=2, observed_epoch=5, receipt_qpc=110)
            before = dict(settings=dict(settings, NRDLSSMFGModel=(model + 1) % 4),
                          streamline=dict(output_generation=81, installed_model=(model + 1) % 4))
            check = event["streamline_check"] = capture.streamline_target(event, before, settings)
            self.assertEqual(check["name"], name)
            stream = dict(installed_model=model, output_generation=94, sampled_ns=140_000_000, sdk_group_multiplier=2)
            for change in (None, dict(installed_model=None), dict(installed_model=False),
                           dict(installed_model=(model + 1) % 4), dict(sdk_group_multiplier=1),
                           dict(sdk_group_multiplier=None, submitted_multiplier=2), dict(output_generation=81),
                           dict(sampled_ns=109_000_000), dict(sampled_ns=115_000_000), dict(sampled_ns=151_000_000)):
                with self.subTest(name=name, change=change):
                    event["runtime"] = dict(streamline=None if change is None else dict(stream, **change),
                                            nvidia_vfg=dict(model=model, generated_presents_accepted=5))
                    self.assertFalse(capture.observe_streamline(event, settings, 150, 1000, 125))
            event["runtime"] = dict(streamline=stream)
            self.assertFalse(capture.observe_streamline(event, dict(settings, NRIndependentFG=0), 150, 1000, 125))
            self.assertFalse(capture.observe_streamline(event, settings, 150, 1000))
            self.assertTrue(capture.observe_streamline(event, settings, 150, 1000, 125))
            self.assertEqual(check["first"]["reason"], "streamline_unavailable")
            self.assertEqual(check["last"]["installed_model"], model)
            self.assertEqual(check["last"]["display_epoch"], 5)
            self.assertEqual(check["last"]["output_generation"], 94)

    def test_streamline_same_model_disabled_and_standalone_routes(self):
        settings = dict(NRIndependentFG=2, NRIndependentFGBackend=3, NRDLSSMFGModel=0)
        stream = dict(output_generation=17, installed_model=0, sampled_ns=160_000_000, sdk_group_multiplier=3)
        before = dict(settings=settings, streamline=stream)
        event = dict(key="NRDLSSMFGModel", value=0, sent_epoch=2, observed_epoch=2, receipt_qpc=120,
                     runtime=dict(streamline=stream))
        event["streamline_check"] = capture.streamline_target(event, before, settings)
        self.assertFalse(event["streamline_check"]["model_changed"])
        self.assertTrue(capture.observe_streamline(event, settings, 180, 1000))
        for changes in (dict(NRIndependentFG=0), dict(NRIndependentFGBackend=2), dict(NRIndependentFGBackend=1),
                        dict(NRIndependentFGBackend=0)):
            inactive = dict(settings, **changes)
            self.assertIsNone(capture.streamline_target(event, dict(settings=inactive), inactive))
        for key, value in (("NRIndependentFG", 0), ("NRIndependentFGBackend", 1), ("NRHdrBackend", 1)):
            self.assertIsNone(capture.streamline_target(dict(key=key, value=value), before, settings))
        for key, value, old in (("NRIndependentFG", 2, 0), ("NRIndependentFGBackend", 3, 1)):
            prior = dict(settings, **{key: old})
            target = capture.streamline_target(dict(key=key, value=value), dict(settings=prior), settings)
            self.assertEqual(target["expected_model"], 0)

    def test_streamline_waits_through_handoff_without_resending_set(self):
        for completes in (True, False):
            with self.subTest(completes=completes), patch.object(capture, "Client") as client, \
                    patch.object(capture, "check_windows"), patch.object(capture, "clock") as clock:
                child, feed = Mock(), Mock()
                child.poll.return_value = None
                feed.hz, feed.epoch, feed.locked = 1000, 2, True
                feed.handing_off.return_value = False
                feed.observation = dict(output_rebinds=[])
                settings = dict(NRIndependentFG=1, NRIndependentFGBackend=3, NRDLSSMFGModel=1)
                original = dict(output_generation=81, installed_model=2, sdk_group_multiplier=2, sampled_ns=99_000_000)
                command = dict(key="NRDLSSMFGModel", value=1, offset_ms=0)
                report = dict(source={}, output=dict(pid=20, created=124), hot_settings=[command], start_qpc=100,
                              dev_before=dict(fg=dict(settings=dict(settings, NRDLSSMFGModel=2), streamline=original)))
                schedule = capture.HotSchedule(report, feed, child, 600)

                def mutate(key, value, **kwargs):
                    schedule.journal("dev_control_request", request=dict(op="set", id="only"))
                    return dict(ok=True, id="only", status="applied", state=dict(settings=settings))

                def poll(tick, stream):
                    clock.return_value = tick
                    feed.frames.append(dict(display_epoch=feed.epoch, sequence=tick, presented_qpc=tick - 2, source_qpc=tick - 5))
                    client.return_value.status.return_value = dict(ok=True, status="observed",
                        state=dict(available=True, settings=settings, streamline=stream))
                    return schedule.step(tick)

                client.return_value.set.side_effect = mutate
                feed.frames = []
                poll(100, None)
                poll(130, dict(original, sampled_ns=129_000_000))
                client.return_value.status.assert_not_called()
                feed.epoch = 5
                feed.observation["output_rebinds"].append(
                    dict(phase="visible", display_epoch=5, qpc=180, preceding_request_id="only"))
                poll(230, None)
                client.return_value.status.assert_not_called()
                ready = dict(output_generation=94, installed_model=1, sdk_group_multiplier=2, sampled_ns=420_000_000)
                poll(330, dict(ready, sdk_group_multiplier=None, sampled_ns=329_000_000))
                self.assertNotIn("readback_qpc", command)
                if completes:
                    self.assertEqual(poll(430, ready), 600)
                    self.assertEqual(command["readback_qpc"], 430)
                    self.assertEqual(command["streamline_check"]["attempts"], 2)
                    self.assertTrue(command["streamline_check"]["verified"])
                    self.assertEqual(schedule.index, 1)
                else:
                    poll(430, None)
                    with self.assertRaisesRegex(TimeoutError, "XeSS-FG.*streamline_unavailable"):
                        poll(600, None)
                    self.assertNotIn("readback_qpc", command)
                    self.assertEqual(schedule.index, 0)
                client.return_value.set.assert_called_once()

    def test_first_visible_frame_can_precede_long_sdk_startup(self):
        event = dict(sent_epoch=2, receipt_qpc=110,
                     streamline_check=dict(name="Frayxel-FG", model_changed=True, verified=False))
        feed = Mock(locked=True, hz=1000, epoch=5)
        feed.handing_off.return_value = False
        feed.frames = [dict(sequence=710, display_epoch=5, presented_qpc=200)]
        child = Mock()
        child.poll.return_value = None
        with patch.object(capture, "Client"), patch.object(capture, "check_windows") as check, \
                patch.object(capture, "clock") as clock:
            report = dict(source={}, output=dict(pid=20, created=124), start_qpc=100, hot_settings=[])
            schedule = capture.HotSchedule(report, feed, child, 5000)
            schedule.events.append(event)
            schedule.limit = 5000
            clock.return_value = 3200
            self.assertIsNone(schedule.guard()[1])
            feed.frames.append(dict(sequence=714, display_epoch=5, presented_qpc=3607))
            clock.return_value = 3610
            self.assertEqual(schedule.guard()[1]["sequence"], 714)
            self.assertEqual(check.call_count, 2)
            clock.return_value = 5000
            with self.assertRaises(TimeoutError):
                schedule.guard()

    def test_read_only_pipe_timeout_needs_a_new_present_within_the_same_interval(self):
        for kind in ("I/O", "connection"):
            with self.subTest(kind=kind), patch.object(capture, "Client") as client, \
                    patch.object(capture, "check_windows"), patch.object(capture, "clock") as clock, \
                    patch.object(capture.time, "monotonic") as monotonic:
                api = client.return_value
                feed = Mock(hz=1000, locked=True, epoch=1, observation=None)
                feed.handing_off.return_value = False
                child = Mock()
                child.poll.return_value = None
                commands = capture.hot_schedule(["0:NeuralUplift=1", "5:NeuralUplift=0"], 10)
                report = dict(source={}, output=dict(pid=20, created=124), start_qpc=100, hot_settings=commands)
                schedule = capture.HotSchedule(report, feed, child, 10100)
                tick = [100]
                clock.side_effect = lambda: tick[0]
                monotonic.side_effect = lambda: tick[0] / 1000
                state = dict(available=True, settings=dict(NeuralUplift=True))
                api.set.return_value = dict(ok=True, status="applied", state=state)
                error = f"Development pipe {kind} deadline expired"

                def status(deadline):
                    if api.status.call_count == 1:
                        self.assertAlmostEqual(deadline, 3.14)
                        tick[0] = 3140
                        raise TimeoutError(error)
                    self.assertAlmostEqual(deadline, 5.1)
                    return dict(ok=True, status="observed", state=state)

                def step(now, seq, shown):
                    tick[0] = now
                    feed.frames = [dict(display_epoch=1, sequence=seq, presented_qpc=shown, source_qpc=shown - 3)]
                    return schedule.step(now)

                api.status.side_effect = status
                step(100, 1, 95)
                self.assertGreater(step(140, 2, 137), 3140)
                step(3200, 2, 3195)  # Same sequence despite a later timestamp.
                step(3250, 3, 3139)  # Retired after timeout but presented before it.
                api.status.assert_called_once()
                self.assertNotIn("readback_qpc", commands[0])
                self.assertEqual(step(3300, 4, 3290), 5100)
                self.assertEqual(commands[0]["readback_qpc"], 3300)
                self.assertEqual(commands[0]["status_timeouts"], [
                    dict(operation="status", sequence=2, display_epoch=1, started_qpc=140,
                         expired_qpc=3140, limit_qpc=5100, error=error)])
                self.assertEqual(api.status.call_count, 2)
                api.set.assert_called_once()
                self.assertNotIn("receipt", commands[1])

    def test_no_status_retry_after_expiry_mutation_marker_or_unknown_failure(self):
        for failure in ("expired", "set", "marker", "unknown", "other"):
            with self.subTest(failure=failure), patch.object(capture, "Client") as client, \
                    patch.object(capture, "check_windows"), patch.object(capture, "clock") as clock:
                api = client.return_value
                child, feed = Mock(), Mock(hz=1000, locked=True, epoch=1, observation=None)
                child.poll.return_value = None
                feed.handing_off.return_value = False
                key, value = ("NRHdrBackend", 1) if failure == "marker" else ("NeuralUplift", True)
                event = dict(key=key, value=value, offset_ms=0)
                report = dict(source={}, output=dict(pid=20, created=124), start_qpc=100, hot_settings=[event])
                schedule = capture.HotSchedule(report, feed, child, 1000)
                state = dict(available=True, settings={key: value})
                api.set.return_value = dict(ok=True, status="applied", state=state)
                api.status.return_value = dict(ok=True, status="observed", state=state)
                error = TimeoutError("Development pipe I/O deadline expired")
                if failure == "set":
                    api.set.side_effect = error
                elif failure == "marker":
                    api.sr_output_marker.side_effect = error
                elif failure == "unknown":
                    api.status.side_effect = TimeoutError("Development control deadline expired")
                elif failure == "other":
                    api.status.side_effect = capture.ProtocolError("Development pipe I/O deadline expired")
                else:
                    def expire(**kwargs):
                        clock.return_value = 1000
                        raise error
                    api.status.side_effect = expire
                feed.frames = [dict(display_epoch=1, sequence=1, presented_qpc=98, source_qpc=95)]
                clock.return_value = 100
                with self.assertRaises(capture.ProtocolError if failure == "other" else TimeoutError):
                    schedule.step(100)
                    clock.return_value = 150
                    feed.frames = [dict(display_epoch=1, sequence=2, presented_qpc=145, source_qpc=140)]
                    schedule.step(150)
                self.assertEqual("status_timeouts" in event, failure == "expired")
                self.assertIn("error", event)
                self.assertNotIn("readback_qpc", event)
                self.assertEqual(schedule.index, 0)
                api.set.assert_called_once()
                self.assertEqual(api.status.call_count, int(failure != "set"))

    def test_queue_commit_waits_for_an_independent_swap_chain_readback(self):
        event, = capture.hot_schedule(["0:NRCarrierQueueLimit=2"], 4)
        settings = dict(NRCarrierQueueLimit=2)
        schedule = Mock()
        for actual in (None, 1, True, 2.0, 2):
            state = dict(available=True, settings=settings, carrier_queue_limit=actual)
            schedule.client.status.return_value = dict(ok=True, status="observed", state=state)
            result = capture.HotSchedule.observe(schedule, event, 2)
            self.assertIs(result, settings if type(actual) is int and actual == 2 else None)
            self.assertIs(event["readback"]["observed"], actual)

    def test_hot_fullscreen_uses_the_source_mode_status(self):
        follow, automatic = capture.hot_schedule(["0:NRFullscreenMode=0", "5:NRFullscreenMode=2"], 10)
        self.assertIs(type(follow["value"]), int)
        self.assertEqual((follow["value"], automatic["value"]), (0, 2))
        schedule = Mock()
        state = dict(available=True, settings={"NRFullscreenMode": 2})
        schedule.client.status.return_value = dict(ok=True, status="observed", state=state)
        self.assertIs(capture.HotSchedule.observe(schedule, automatic, 2), state["settings"])
        self.assertEqual(automatic["readback"], dict(method="status", value=2))
        state["settings"]["NRFullscreenMode"] = 0
        with self.assertRaisesRegex(RuntimeError, "readback mismatch"):
            capture.HotSchedule.observe(schedule, automatic, 3)
        with self.assertRaises(ValueError):
            capture.hot_schedule(["1:NRFullscreenMode=3"], 4)

    def test_scene_toggle_uses_the_scene_query_after_the_set_receipt(self):
        event, = capture.hot_schedule(["0:NRSceneFeed=0"], 4)
        schedule = Mock()
        state = dict(available=True, settings={})
        schedule.client.status.return_value = dict(ok=True, status="observed", state=state)
        requested = dict(NRSceneFeed=False)
        schedule.client.scene_feed.return_value = dict(ok=True, status="complete", scene_feed=dict(requested=requested))
        self.assertIs(capture.HotSchedule.observe(schedule, event, 2), state["settings"])
        schedule.client.scene_feed.assert_called_once_with("read", deadline=2)
        self.assertIs(event["readback"]["value"], False)
        requested["NRSceneFeed"] = True
        with self.assertRaisesRegex(RuntimeError, "readback mismatch"):
            capture.HotSchedule.observe(schedule, event, 3)

    def test_hot_schedule_uses_exact_names_times_and_json_types(self):
        plan = capture.hot_schedule(["0.125:NeuralUplift=1", "1:NeuralUplift=0",
                                     "2:NRUnifiedDLSSSR=1", "3:NRIndependentFG=1", "3.5:NRDLSSMFGModel=0"], 4)
        self.assertEqual(plan[0]["offset_ms"], 125)
        self.assertIs(plan[0]["value"], True)
        self.assertIs(plan[1]["value"], False)
        self.assertIs(plan[2]["value"], True)
        self.assertIs(type(plan[3]["value"]), int)
        self.assertIs(type(plan[4]["value"]), int)
        off, on = capture.hot_schedule(["1:NRSceneFeed=0", "2:NRSceneFeed=1"], 3)
        self.assertIs(off["value"], False)
        self.assertIs(on["value"], True)
        with self.assertRaises(ValueError):
            capture.hot_schedule(["1:NRSceneFeed=2"], 3)
        hud = "NRIndependentFGFrayxelHudProtection"
        edits = capture.hot_schedule([f"1:{hud}=0", f"2:{hud}=1"], 4)
        self.assertEqual([entry["value"] for entry in edits], [0, 1])
        self.assertTrue(all(type(entry["value"]) is int for entry in edits))
        self.assertEqual(capture.HOT_KEYS[hud][2], "receipt")
        with self.assertRaises(ValueError):
            capture.hot_schedule([f"1:{hud}=2"], 4)
        for bad in (["0:Unknown=1"], ["1:NeuralUplift=true"], ["1:neuraluplift=1"], ["1:NRHdrBackend=4"],
                    ["2:NRDLSSMFGModel=4"], ["2:NRCarrierQueueLimit=0"], ["2:NRCarrierQueueLimit=3"],
                    ["2:NRVideoSRPassesBefore=5"],
                    ["3:NRVideoSRMode=3"], ["2:NRDLSSMFGMultiplier=1"], ["1:NRDLSSSRGlobalRatio=3332"],
                    ["0.0001:NRIndependentFG=1"], ["4:NRIndependentFG=0"], ["3:NeuralUplift=01"],
                    ["3:NeuralUplift=0", "3.000:NRVideoSRMode=1"], ["3:NeuralUplift=1", "2:NeuralUplift=0"]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                capture.hot_schedule(bad, 4)
        self.args.hot_settings = ["0:NeuralUplift=1"]
        with self.assertRaisesRegex(ValueError, "DEV capture"):
            capture.capture(self.args)
        self.args.dev, self.args.observe_rebind, self.args.reflex = "required", True, True
        with self.assertRaisesRegex(ValueError, "separate Reflex"):
            capture.capture(self.args)
        self.args.hot_settings, self.args.reflex = [], False
        with self.assertRaisesRegex(ValueError, "requires hot settings"):
            capture.capture(self.args)
        self.assertFalse(self.args.output.exists())

    def test_hot_pipeline_requires_matching_active_fixture(self):
        self.args.carrier = self.root / "NR-Nexus-Carrier/nexus-carrier.exe"
        self.args.jsonl = self.args.carrier.with_name("NR-Nexus-Bridge.jsonl")
        self.args.hot_settings = ["0:NRIndependentFG=0"]
        source = dict(pid=10, path=str(self.root / "source_app.exe"), created=123, hwnd=41)
        capture.write_json(self.root / "foreground.json", source)
        capture.write_json(self.root / "request.json", dict(dev=True, capture_seconds=self.args.seconds,
                                                           hot_settings=self.args.hot_settings))
        capture.write_json(self.root / "artifact-lifecycle.json", dict(status="Running", ownerPid=11,
                           entry=str(capture.runner.ROOT / "tests/cross_api/pipeline.ps1")))
        with patch.object(capture.runner, "acceptance_owner_is_parent", return_value=True) as owner:
            capture.check_hot_fixture(self.args, self.args.output, dict(source=source))
            for changed in (dict(hwnd=9), dict(created=124), dict(path="unrelated.exe")):
                with self.assertRaisesRegex(RuntimeError, "active source"):
                    capture.check_hot_fixture(self.args, self.args.output, dict(source=dict(source, **changed)))
            owner.return_value = False
            with self.assertRaisesRegex(RuntimeError, "active source"):
                capture.check_hot_fixture(self.args, self.args.output, dict(source=source))

    def test_timed_capture_uses_one_bound_client_and_preserves_failed_events(self):
        # Real envelope validation and mutation recovery, synthetic transport,
        # QPC, process lifetimes, diagnostic stream and physical receipts.
        processor = self.root / "NR-Nexus-Carrier/nexus-carrier.exe"
        processor.parent.mkdir()
        processor.touch()
        source = dict(pid=10, path=str(self.root / "game.exe"), created=123, hwnd=41)
        output = dict(pid=20, path=str(processor), created=124, hwnd=42)
        self.args.binding = dict(source=source, child=dict(output, generation=1), bits=32, api=0x10000, offset=0)
        self.args.dev, self.args.seconds, self.args.carrier = "required", 2, processor
        self.args.hot_settings = ["0.1:NeuralUplift=1", "0.4:NRUnifiedDLSSSR=1", "0.7:NRHdrBackend=1",
                                  "1:NRIndependentFG=1", "1.3:NRVideoSRMode=2", "1.6:NRIndependentFG=0"]
        self.args.jsonl = self.stream = processor.with_name("NR-Nexus-Bridge.jsonl")
        client_type = capture.Client
        for case in ("ok", "focus", "identity", "missing", "type", "rejected", "stopped", "rebind", "phased", "silent"):
            with self.subTest(case=case), ExitStack() as stack:
                self.args.output = self.root / case
                self.args.observe_rebind = case in ("rebind", "phased", "silent")
                self.stream.write_text("")
                self.append([dict(HEADER, api=0x10000)])
                tick, mutations, settings = [20], [], {}
                def tick_forward(seconds):
                    first = tick[0]
                    tick[0] += max(1, round(1000 * seconds))
                    rows = [frame(i) for i in range(first // 10, tick[0] // 10 + 1)
                            if first < i * 10 + 6 <= tick[0]]
                    if case == "phased":
                        for phase, epoch, seq, stamp in (("source", 2, 25, 250), ("created", 3, 25, 265),
                                                          ("visible", 4, 32, 329)):
                            if first < stamp <= tick[0]:
                                self.append([dict(HEADER, type="output", phase=phase, sequence=seq, qpc=stamp,
                                                  display_epoch=epoch, flags=4, hr=0)])
                        rows = [row for row in rows if not 25 <= row["sequence"] < 32]
                        for row in rows:
                            if row["sequence"] == 32:
                                row.update(display_epoch=3, visible=False)
                            elif row["sequence"] > 32:
                                row.update(display_epoch=4)
                    elif self.args.observe_rebind:
                        for row in rows:
                            if row["sequence"] >= 25:
                                row["display_epoch"] = 2
                        if case == "rebind" and first < 250 <= tick[0]:
                            self.append([dict(HEADER, type="output", sequence=25, qpc=250, display_epoch=2,
                                              flags=4, hr=0)])
                    self.append(session(rows)[1:-1])

                def exchange(payload, deadline):
                    req = json.loads(payload)
                    state = dict(pid=20, process_created="124", available=True, settings=dict(settings),
                                 successful_source_frames=tick[0] // 10)
                    reply = dict(ok=True, id=req["id"], status="observed", state=state)
                    if req["op"] == "set":
                        mutations.append(req)
                        settings[req["key"]] = req["value"]
                        state["settings"] = dict(settings)
                        reply.update(status="applied")
                        if case == "type":
                            state["settings"][req["key"]] = 1
                        if case == "rejected":
                            reply.update(ok=False, status="rejected", reason="configuration_busy")
                        if case == "stopped":
                            raise TimeoutError("simulated change in progress")
                    elif req["op"] == "sr_output_marker":
                        reply.update(settings=dict(settings), hdr=dict(accepted=0), video_sr=dict(accepted=4))
                    else:
                        if case == "missing":
                            state["settings"] = {}
                        for key in ("NRUnifiedDLSSSR", "NRHdrBackend", "NRVideoSRMode"):
                            state["settings"].pop(key, None)
                    return json.dumps(reply).encode()

                def client(pid, created, **kwargs):
                    self.assertEqual((pid, created), (20, 124))
                    return client_type(pid, created, transport=SimpleNamespace(exchange=exchange), **kwargs,
                                       identity_probe=lambda _: 125 if case == "identity" and mutations else 124)

                def windows(*_):
                    if case == "focus" and mutations:
                        raise RuntimeError("lost foreground")

                child = Mock(pid=55, returncode=0)
                child.poll.return_value = None
                def start(command, **kwargs):
                    if case == "phased":
                        self.assertEqual(command[command.index("--source-pid") + 1], "10")
                        companion = Path(command[command.index("--source-output") + 1])
                        companion.write_text(wire((packet(i, role="U", chain=3, window=41)
                                                   for i in range(25, 33)), pid=10))
                    kwargs["stdout"].write(wire(packet(i, chain=8 if self.args.observe_rebind and i >= 25 else 7)
                                                for i in range(2, 240)).encode())
                    kwargs["stdout"].flush()
                    return child

                def fake(obj, name, **kwargs):
                    return stack.enter_context(patch.object(obj, name, **kwargs))

                fake(capture, "clock", side_effect=lambda *a: 1000 if a else tick[0])
                fake(capture.time, "sleep", side_effect=tick_forward)
                fake(capture, "owner", side_effect=[source.copy(), output.copy()])
                fake(capture.runner, "process_inventory", return_value=[dict(ProcessId=20, ParentProcessId=10,
                     ExecutablePath=str(processor), CommandLine=f'"{processor}" --session 12')])
                fake(capture, "check_windows", side_effect=windows)
                fake(capture, "Client", side_effect=client)
                fake(capture.subprocess, "Popen", side_effect=start)
                stack.enter_context(patch.dict(capture.os.environ, NR_NEXUS_OBSERVE_SOURCE="1" if case == "phased" else "0",
                                               NR_NEXUS_DUAL_PRESENTMON="", NR_NEXUS_DUAL_PRESENTMON_SHA256=""))
                retire = fake(capture, "retire_logger")
                if case in ("ok", "rebind", "phased"):
                    report = capture.capture(self.args)
                    self.assertFalse(report["steady_state"])
                    self.assertIsNone(report["presentmon"]["displayed_content_per_base"])
                    if case in ("rebind", "phased"):
                        self.assertTrue(report["rebind_observed"])
                        self.assertIsNone(report["presentmon"]["chain"])
                        self.assertEqual([s["chain"] for s in report["presentmon"]["segments"]], [7, 8])
                        self.assertEqual([e["sent_epoch"] for e in report["hot_settings"]],
                                         [1] + [4 if case == "phased" else 2] * 5)
                        if case == "phased":
                            self.assertEqual(report["output_handoffs"][0]["last_hidden_sequence"], 32)
                            source_trace = report["source_presentmon"]
                            self.assertTrue(source_trace["available"])
                            self.assertEqual(source_trace["handoffs"][0]["hardware"], 8)
                            self.assertEqual(source_trace["handoffs"][0]["maximum_observed_gap_ms"], 10)
                            self.assertEqual(source_trace["sha256"], capture.runner.sha(source_trace["path"]))
                        self.assertEqual(report["output_rebinds"][0]["preceding_request_id"],
                                         report["hot_settings"][0]["request_id"])
                    else:
                        self.assertEqual(len(report["hot_intervals"]), 7)
                    self.assertEqual(len(mutations), 6)
                    for change in report["hot_settings"]:
                        self.assertEqual(change["target_qpc"], report["start_qpc"] + change["offset_ms"])
                        self.assertEqual(change["sent_qpc"], change["target_qpc"])
                        self.assertLess(change["prior_sequence"], change["observed_sequence"])
                        self.assertEqual(change["value"], change["readback"]["value"])
                    self.assertEqual(report["hot_settings"][2]["runtime"]["hdr"]["accepted"], 0)
                else:
                    with self.assertRaises(RuntimeError):
                        capture.capture(self.args)
                    failed = capture.read(self.args.output / "capture.json")
                    self.assertFalse(failed["ok"])
                    self.assertIn("error", failed)
                    self.assertEqual(len(mutations), 1)
                    self.assertNotIn("sent_qpc", failed["hot_settings"][1])
                    if case == "rejected":
                        self.assertEqual(failed["hot_settings"][0]["receipt"]["reason"], "configuration_busy")
                child.stdin.close.assert_called_once_with()
                retire.assert_called_once()

    def test_physical_packets_reject_loss_mismatched_pid_multiple_chains_and_hidden_windows(self):
        path = self.root / "sample.npm1"
        valid = packet(3) + packet(4)
        for bad in (wire(valid, pid=9), wire(valid, hz=89), wire(valid + packet(5, chain=12)),
                    wire(valid + packet(5, window=100)), wire(packet(4, window=100)),
                    wire(valid + "NPM1 STATUS lost 1\n"), wire(valid).split("NPM1 STATUS ended")[0]):
            path.write_text(bad, encoding="utf-8")
            with self.assertRaises(RuntimeError):
                capture.output_packets(path, HEADER, 24, 58)

    def test_presentmon_drain_uses_same_chain_and_hwnd_without_extending_sample(self):
        path = self.root / "sample.npm1"
        before = wire(packet(3) + packet(4) + packet(6, chain=8) + packet(7, window=100))
        path.write_text(before, encoding="ascii")
        self.assertFalse(capture.output_packets(path, HEADER, 24, 58)[1]["tail_observed"])
        late = packet(8) + "NPM1 STATUS ended 0\n"
        path.write_text(before.split("NPM1 STATUS ended")[0] + late[:11], encoding="ascii")

        def complete(_):
            with path.open("a", encoding="ascii") as stream:
                stream.write(late[11:])

        child = Mock()
        child.poll.return_value = None
        with patch.object(capture.time, "sleep", side_effect=complete) as wait:
            capture.wait_output_tail(path, 42, 24, 58, child, capture.time.monotonic() + 1)
            wait.assert_called_once()
        packets, report = capture.output_packets(path, HEADER, 24, 58)
        self.assertEqual((len(packets), report["hardware"], report["tail_observed"]), (2, 2, True))
        child.poll.return_value = 1
        with self.assertRaises(RuntimeError):
            capture.wait_output_tail(path, 42, 24, 150, child, capture.time.monotonic() + 1)

    def test_hardware_dxgi_and_matching_source_ping_only(self):
        xml, packets = xml_trace()
        receipt = dict(qpc_frequency=1000, session="test")
        events, pcl = capture.decode(xml, receipt, 123)
        events.append(dict(provider="Nexus", name="StandaloneVfgDx12Present", pid=123, tid=7, qpc=17,
                           properties=dict(HResult=0, PhysicalSwapChain=24, OutputLimitOwner=2, SyncInterval=1,
                                           Multiplier=3, OutputLimitFps=95, OutputLimitWaitCount=150)))
        self.assertEqual(sum(e["name"] == "PCLStatsInput" for e in pcl), 1)
        header = dict(CARRIER, processor_pid=123, frequency=1000)
        rows = [dict(sequence=149, source_qpc=1, submitted_qpc=1, display_epoch=4),
                dict(sequence=150, source_qpc=3, input_ping=811, display_epoch=4),
                dict(sequence=151, presented_qpc=60)]
        result = capture.analyze_reflex(header, rows, packets, events, pcl)
        # Reusing the chain address must not reuse a probe from another epoch.
        shifted = [packet._replace(start=packet.start + 100, displays=[
            display._replace(stamp=display.stamp + 100) for display in packet.displays]) for packet in packets]
        visible = [dict(row, display_epoch=4) for row in rows] + [
            dict(sequence=201, source_qpc=101, submitted_qpc=101, display_epoch=7),
            dict(sequence=202, source_qpc=154, presented_qpc=160, display_epoch=7)]
        split = capture.analyze_reflex(header, visible, {4: packets, 7: shifted}, events, pcl)
        self.assertEqual([s["identity"]["display_epoch"] for s in split["segments"]], [4, 7])
        self.assertEqual([s["counts"]["linked"] for s in split["segments"]], [1, 0])
        self.assertEqual(split["counts"]["linked"], 1)
        first, second = (s["streamline_receipts"] for s in split["segments"])
        self.assertEqual((first["available"], first["confirmed"], first["guide_samples"]), (True, 1, 0))
        self.assertIsNone(first["states"][0]["Tagged"])
        self.assertFalse(second["available"])
        self.assertNotIn("periods", split)
        self.assertEqual((result["counts"]["linked"], result["hardware_dxgi"]), (1, 3))
        self.assertEqual(result["samples"][0]["input_to_base"], 43)
        self.assertEqual(result["policy"]["nvidia_vfg"][0]["OutputLimitFps"], 95)
        self.assertEqual(result["policy"]["dxgi"][0]["samples"], 3)
        for phase in (packets[0]._replace(start=16), packets[0]._replace(chain=42),
                      packets[0]._replace(displays=[packets[0].displays[0]._replace(hardware=False)]),
                      packets[0]._replace(displays=[packets[0].displays[0]._replace(role="R")])):
            result = capture.analyze_reflex(header, rows, [phase, *packets[1:]], events, pcl)
            self.assertEqual(result["samples"], [])
        self.assertIsNone(result["periods"]["capture"]["display"]["fps"])
        stale = [dict(e, qpc=0) if e["name"] == "PCLStatsInput" else e for e in pcl]
        self.assertEqual(capture.analyze_reflex(header, rows, packets, events, stale)["samples"], [])
        rows[1]["input_ping"] = 777
        result = capture.analyze_reflex(header, rows, packets, events, pcl)
        self.assertEqual((result["receipt_mismatches"], result["samples"]), (1, []))
        with self.assertRaisesRegex(ValueError, "loss"):
            capture.decode(xml_trace(lost=2)[0], receipt, 123)

    def test_streamline_receipts_distinguish_tags_and_phases_from_confirmation(self):
        def host(tick, token, **changes):
            props = dict(Epoch=2, Sequence=token + 9, Token=token, NativeDLSSG=True, Tagged=True,
                         ColorOnly=False, Confirmed=True, Result=0, Reported=2, RecordedMask=1,
                         GuideJitterX4096=-1024, GuideJitterY4096=0, GuideMotionJittered=True,
                         GuideClipToPrevious=True, GuideClip8Q=-23)
            props.update(changes)
            return dict(name="StandaloneXeFGStreamline", pid=123, tid=6, qpc=tick, properties=props)

        zeros = dict.fromkeys(capture.SL_GUIDES, 0)
        xml, packets = xml_trace(host_fields=dict(NativeDLSSG=False, Tagged=True, ColorOnly=False,
            Confirmed=False, Reset=True, Disabled=1, DisabledBy="SourceReset", RecordedMask=0,
            GuideJitterX4096=0, GuideJitterY4096="bad", GuideMotionJittered=False,
            GuideClipToPrevious=False, GuideClip8Q=999), extra=[
                host(2, 42), host(3, 43), host(18, 44), host(19, 45, ColorOnly=True, **zeros),
                host(20, 46, Tagged=False, Confirmed=False, Result=-1, Rejected=1, RejectedBy="PhaseIdentity", **zeros),
                host(60, 47)])
        events, pcl = capture.decode(xml, dict(qpc_frequency=1000, session="test"), 123)
        rows = [dict(sequence=149, source_qpc=1, submitted_qpc=3, display_epoch=4),
                dict(sequence=150, source_qpc=3, input_ping=811, display_epoch=4),
                dict(sequence=151, presented_qpc=60)]
        result = capture.analyze_reflex(dict(CARRIER, processor_pid=123, frequency=1000), rows, packets, events, pcl)
        self.assertEqual(sum(g["samples"] for g in result["policy"]["streamline"]), 4)
        self.assertEqual(len(result["groups"][0]["screens"]), 3)
        summary = result["streamline_receipts"]
        self.assertEqual((summary["events"], summary["confirmed"], summary["guide_samples"]), (5, 3, 3))
        xefg, native, color, rejected = summary["states"]
        self.assertEqual(xefg["unconfirmed"], [dict(Epoch=2, Sequence=50, Token=41)])
        self.assertEqual((xefg["Reset"], xefg["DisabledBy"], xefg["RecordedMask"]), (1, "SourceReset", 0))
        self.assertEqual(xefg["guides"], [dict(GuideJitterX4096=0, GuideJitterY4096=None,
            GuideMotionJittered=0, GuideClipToPrevious=0, GuideClip8Q=None, samples=1)])
        self.assertEqual((native["NativeDLSSG"], native["Tagged"], native["samples"]), (1, 1, 2))
        self.assertEqual(native["guides"], [dict(GuideJitterX4096=-1024, GuideJitterY4096=0,
            GuideMotionJittered=1, GuideClipToPrevious=1, GuideClip8Q=-23, samples=2)])
        self.assertNotIn("unconfirmed", native)
        self.assertNotIn("guides", color)
        self.assertNotIn("guides", rejected)
        self.assertEqual((rejected["RejectedBy"], rejected["unconfirmed"][0]["Token"]), ("PhaseIdentity", 46))

    def test_staged_layers_follow_the_actual_color_edit_and_epoch(self):
        def layer(qpc, task, pid=123, epoch=2, **fields):
            return dict(name=task, pid=pid, tid=8, qpc=qpc, properties=dict(Epoch=epoch, Sequence=42, **fields))

        tag = dict(BaseFormat=24, HudlessFormat=24, InputHudless="0x50", TaggedHudless=85,
                   OutputColorSpace=12, ColorVersion=7)
        xml, packets = xml_trace(extra=[
            layer(3, "SceneLayerStagedProbe", Handoff=64, Reason="apart"),
            layer(4, "StandaloneXeFGGuideSource", SceneHudless=64, SrEditedHudless=80, ColorVersion=7),
            layer(5, "StandaloneXeFGGuideAccepted", **tag),
            layer(6, "StandaloneXeFGGuideAccepted", **dict(tag, ColorVersion=8)),
            layer(7, "StandaloneFsrGenerate", SourceHudless=64, Hudless=86, SdkResult=0),
            layer(8, "StandaloneFsrGenerate", epoch=3, SourceHudless=64, Hudless=86, SdkResult=1),
            layer(9, "StandaloneXeFGGuideAccepted", pid=456, **tag),
            layer(60, "StandaloneXeFGGuideAccepted", **tag)])
        events, pcl = capture.decode(xml, dict(qpc_frequency=1000, session="test"), 123, source_pid=456)
        rows = [dict(sequence=149, source_qpc=1, submitted_qpc=3, display_epoch=4),
                dict(sequence=150, source_qpc=3, input_ping=811, display_epoch=4),
                dict(sequence=151, presented_qpc=60, display_epoch=4)]
        result = capture.analyze_reflex(dict(CARRIER, processor_pid=123, frequency=1000), rows, packets, events, pcl)
        layers = result["scene_layers"]
        self.assertEqual((layers["handoffs"], layers["reasons"]), (1, {"apart": 1}))
        self.assertCountEqual([(r["backend"], r["linked"], r["sdk_success"], r["events"])
                               for r in layers["deliveries"]],
                              [("xefg", True, True, 1), ("xefg", False, True, 1),
                               ("fsr", True, True, 1), ("fsr", False, False, 1)])
        groups = {(r["backend"], r["linked"]): r["frames"][0] for r in layers["deliveries"]}
        self.assertEqual(groups["xefg", True]["guide"],
                         dict(nr_edited=None, layer_color_changed=None, scene_hudless=True,
                              scene_edited_hudless=None, sr_hudless=None, sr_edited_hudless=True))
        self.assertIsNone(groups["xefg", False]["guide"])
        self.assertIsNone(groups["fsr", True]["guide"])
        self.assertEqual(groups["fsr", False]["epoch"], 3)

    def test_scene_layer_ranges_separate_missing_and_empty_guides(self):
        records = []
        for seq in (10, 11, 11, 13):
            identity = dict(Epoch="2", Sequence=str(seq), ColorVersion=str(seq + 7))
            records.append(("StandaloneXeFGGuideSource", dict(identity, NrEdited="TRUE", LayerColorChanged="0",
                            SceneHudless="0x10", SceneEditedHudless="16", SrHudless="0", SrEditedHudless="bad")))
            records.append(("StandaloneXeFGGuideAccepted", dict(identity, InputHudless="0", TaggedHudless="0")))
        records.extend([("StandaloneXeFGGuideAccepted", dict(identity, Epoch="3", TaggedHudless="0")),
                        ("StandaloneXeFGGuideAccepted", dict(identity, Sequence="bad", TaggedHudless="0"))])
        row, = capture.scene_layers(records)["deliveries"]
        self.assertEqual(row["events"], 6)
        self.assertEqual(row["frames"], [
            dict(epoch=2, input_hudless=False, events=4, unique_frames=3, sequence_ranges=[[10, 11], [13, 13]],
                 guide=dict(nr_edited=True, layer_color_changed=False, scene_hudless=True, scene_edited_hudless=True,
                            sr_hudless=False, sr_edited_hudless=None)),
            dict(epoch=3, input_hudless=None, events=1, unique_frames=1, sequence_ranges=[[13, 13]], guide=None)])

    def test_scene_consumers_keep_inputs_separate(self):
        def event(qpc, sequence, pid=123, **changes):
            fields = dict(Output="0x18", OutputDevice=7, OutputView=0, OutputGeneration=3,
                          Epoch=2, Sequence=sequence, Consumer="nr", Motion="nvof", Depth="game")
            fields.update(changes)
            return dict(name="SceneConsumer", pid=pid, tid=8, qpc=qpc, properties=fields)

        xml, packets = xml_trace(extra=[
            event(2, 41), event(3, 42), event(4, 42), event(5, 43), event(6, 44, Depth="plane"), event(7, 45),
            event(8, 45, Depth="plane"), event(9, 45, Consumer="fg", Motion="amd"), event(10, 42, Epoch=3),
            event(11, 42, OutputView=1), event(12, 42, OutputGeneration=4),
            event(13, 42, pid=456), event(14, 42, pid=999), event(15, "bad"), event(60, 46)])
        events, pcl = capture.decode(xml, dict(qpc_frequency=1000, session="test"), 123, source_pid=456)
        rows = [dict(sequence=149, source_qpc=1, submitted_qpc=3, display_epoch=4),
                dict(sequence=150, source_qpc=3, input_ping=811, display_epoch=4),
                dict(sequence=151, presented_qpc=60, display_epoch=4)]
        result = capture.analyze_reflex(dict(CARRIER, processor_pid=123, frequency=1000), rows, packets, events, pcl)
        scene = result["scene_consumers"]
        self.assertTrue(scene["available"])
        self.assertEqual(scene["rejected"], 1)
        self.assertEqual(len(scene["groups"]), 5)
        group = next(g for g in scene["groups"] if g["consumer"] == "nr" and g["epoch"] == 2
                     and g["view"] == 0 and g["generation"] == 3)
        self.assertEqual((group["output"], group["device"], group["events"], group["unique_frames"]), (24, 7, 6, 4))
        game, plane = group["sources"]
        self.assertEqual(game, dict(motion="nvof", depth="game", events=4, unique_frames=3,
                                    sequence_ranges=[[42, 43], [45, 45]]))
        self.assertEqual(plane, dict(motion="nvof", depth="plane", events=2, unique_frames=2,
                                     sequence_ranges=[[44, 45]]))
        fg = next(g for g in scene["groups"] if g["consumer"] == "fg")
        self.assertEqual(fg["sources"][0]["motion"], "amd")

    def test_exact_qpc_needs_independent_carrier_roles_when_npm1_has_no_token(self):
        xml, packets = xml_trace()
        events, pcl = capture.decode(xml, dict(qpc_frequency=1000, session="test"), 123)
        header = dict(CARRIER, processor_pid=123, frequency=1000)
        rows = [dict(sequence=149, source_qpc=1, submitted_qpc=1, display_epoch=4),
                dict(sequence=150, source_qpc=3, input_ping=811, display_epoch=4),
                dict(sequence=151, presented_qpc=60)]

        def check(wire):
            return capture.analyze_reflex(header, rows, wire, events, pcl)

        def untagged(roles, writer=False):
            wire = []
            for i, (packet, role) in enumerate(zip(packets, roles, strict=True)):
                raw = 0 if writer else {"G": 50, "B": 2, "U": 0}[role]
                data = (f"NPM1 D {packet.chain} {packet.start} {packet.displays[0].stamp} {role} 0 {raw} "
                        f"H 1 2 {101+i} 0 0 0 0")
                if writer:
                    data += f" {1 if role == 'B' else 2} 4 150 {0 if role == 'B' else i+1} 1"
                display = capture.bridge_metrics._receipt(data.split(), packet.chain, packet.start, 1,
                                                          hwnd=packet.hwnd, outcome="S")
                wire.append(packet._replace(displays=[display]))
            return wire

        raw = untagged("GGB")
        for wire in (raw, untagged("GGB", writer=True), [*packets[:2], raw[-1]]):
            self.assertEqual(check(wire)["samples"][0]["input_to_base"], 43)
        self.assertFalse(check([raw[0]._replace(start=16), *raw[1:]])["groups"])
        direct = raw[-1]._replace(displays=[raw[-1].displays[0]._replace(direct_source=(4, 150))])
        for wire in (untagged("UUU"), untagged("BBB"), untagged("BGG"), untagged("GBB"),
                     [*packets[:2], untagged("GGG")[-1]], [*packets[:2], untagged("GGU")[-1]],
                     [*packets[:2], direct]):
            with self.subTest(roles=[packet.displays[0] for packet in wire]):
                result = check(wire)
                self.assertEqual(result["hardware_dxgi"], 3)
                self.assertEqual((result["groups"], result["samples"]), ([], []))

    def test_frayxel_hud_sdk_batch_and_late_retirement_use_the_selected_output(self):
        common = dict(pid=123, tid=8)
        key = dict(Producer="0x123", Epoch=2, Sequence=50, FrameId=6, Quality=2, RequestedPhases=2, ValidMask=3)
        source = dict(common, name="FrayxelSourceBatch", qpc=10, properties=dict(
            key, SdkVersion=0x00080004, SdkCaps=capture.frayxel_trace.HUD_CAP, SdkResult=0, Reset=False,
            ExpectedPrevious=5, PreviousId=5, CurrentId=6, HudSupported=True, HudRequested=False, HudApplied=0))
        gpu = dict(common, name="FrayxelGpuBatch", qpc=80, properties=dict(
            key, RecordQpc=8, GpuBegin=1024, GpuEnd=2048, Frequency=10000, Accepted=1))
        setter = dict(common, name="FrayxelHudApply", qpc=6, properties=dict(
            Producer="0x123", Epoch=2, Sequence=50, HudRequested=False, HudApplied=False, SdkResult=0))
        rows = [dict(sequence=149, source_qpc=1, submitted_qpc=1, display_epoch=4),
                dict(sequence=150, source_qpc=3, input_ping=811, display_epoch=4),
                dict(sequence=151, presented_qpc=60)]
        for retired in (gpu, dict(gpu, pid=456), dict(gpu, pid=999)):
            xml, packets = xml_trace(extra=[setter, source, retired],
                                     host_fields=dict(RequestedPhases=2, OnDemand=True, ColorOnly=True, NativeDLSSG=False))
            events, pcl = capture.decode(xml, dict(qpc_frequency=1000, session="test"), 123, source_pid=456)
            result = capture.analyze_reflex(dict(CARRIER, processor_pid=123, frequency=1000), rows, packets, events, pcl)
            self.assertEqual(result["frayxel"]["verified_groups"], int(retired is gpu))
            state, = result["frayxel"]["states"]
            self.assertEqual((state["applied"], state["display_groups"]), (0, int(retired is gpu)))
            self.assertEqual(result["frayxel"]["setter_calls"][0]["sdk_result"], 0)

    def test_two_etw_sessions_require_the_same_unique_phase_and_physical_scan(self):
        xml, packets = xml_trace()
        events, pcl = capture.decode(xml, dict(qpc_frequency=1000, session="test"), 123)
        header = dict(CARRIER, processor_pid=123, frequency=1000)
        rows = [dict(sequence=149, source_qpc=1, submitted_qpc=1, display_epoch=4),
                dict(sequence=150, source_qpc=3, input_ping=811, display_epoch=4),
                dict(sequence=151, presented_qpc=60)]
        # Separate sessions timestamp the same Present independently.
        packets = [packet._replace(start=packet.start - 1) for packet in packets]
        first = packets[0]
        display, = first.displays

        def check(wire=packets, trace=events, markers=pcl):
            return capture.analyze_reflex(header, rows, wire, trace, markers)

        accepted = check()
        self.assertFalse(accepted["frayxel"]["available"])
        self.assertFalse(accepted["scene_consumers"]["available"])
        self.assertEqual(accepted["dxgi_join"], dict(exact_qpc=0, phase_cross_session=3, unmatched=0,
                                                     etl_minus_npm1_ticks=[1, 1]))
        self.assertEqual(accepted["policy"]["dxgi"], [dict(SyncInterval=None, Flags=512, samples=3)])
        self.assertEqual(accepted["samples"][0]["input_to_base"], 43)
        no_ping = check(markers=[e for e in pcl if e["properties"].get("Marker") != 8])
        self.assertEqual((no_ping["counts"]["groups"], no_ping["counts"]["pings"], no_ping["samples"]), (1, 0, []))
        routes = [dict(pid=123, tid=22, qpc=2, name=name, properties=props, provider="Nexus")
                  for name, props in (("StreamlinePingInbox", dict(ThreadMessage=1, Message=55, ExpectedMessage=55)),
                                      ("StreamlineCarrierRoute", dict(Foreground=1)),
                                      ("StreamlineCarrierPost", dict(SourcePid=456, SourceWindow=56, Posted=1, Error=0)),
                                      ("StreamlineCarrierPost", dict(SourcePid=457, SourceWindow=56, Posted=1, Error=0)))]
        incomplete = check(trace=[e for e in events if e["name"] != "StreamlineCarrierPing"] + routes)
        self.assertEqual(incomplete["probe_route"]["post"], [dict(Posted=1, Error=0, samples=1)])
        self.assertEqual(incomplete["samples"], [])

        for change in (dict(token=0, phase=0, count=0), dict(token=90), dict(phase=2), dict(count=4),
                       dict(role="U"), dict(role="B"), dict(hardware=False), dict(stamp=10)):
            with self.subTest(change=change):
                self.assertFalse(check([first._replace(displays=[display._replace(**change)]), *packets[1:]])["groups"])
        for bad in (first._replace(start=12), first._replace(hwnd=22), first._replace(outcome="U")):
            self.assertFalse(check([bad, *packets[1:]])["groups"])
        self.assertFalse(check([*packets, first._replace(start=15)])["groups"])
        begin = next(e for e in events if e["id"] == 42)
        batch = next(e for e in pcl if e["properties"].get("Marker") == 22)
        for extra in (begin, dict(begin, qpc=14), dict(begin, tid=25)):
            self.assertFalse(check(trace=[*events, extra])["groups"])
        self.assertFalse(check(markers=[*pcl, batch])["groups"])
        for change in (dict(tid=5), dict(qpc=12), dict(properties=dict(pIDXGISwapChain=24, Flags=1))):
            self.assertFalse(check(trace=[dict(e, **change) if e == begin else e for e in events])["groups"])
        with self.assertRaisesRegex(ValueError, "process"):
            check(trace=[*events, dict(begin, pid=999)])
        with self.assertRaisesRegex(ValueError, "process"):
            check(markers=[*pcl, dict(batch, pid=999)])

    def test_pcl_software_probe_split_needs_an_explicit_source_clock(self):
        header = dict(CARRIER, processor_pid=123, frequency=1000)
        rows = [dict(sequence=149, source_qpc=1, submitted_qpc=1, display_epoch=4),
                dict(sequence=150, source_qpc=3, input_ping=811, display_epoch=4),
                dict(sequence=151, presented_qpc=60)]
        post = dict(pid=123, tid=22, qpc=2, name="StreamlineCarrierPost",
                    properties=dict(Ticket=811, SourcePid=456, SourceWindow=56, Posted=1, Error=0))
        relay = dict(pid=456, tid=55, qpc=3, name="BridgeInputRelay",
                     properties=dict(Ticket=811, Relay=1, Flags=1, Foreground=1, SourceWindow=56, RemovalQpc=2))
        status = dict(pid=456, tid=56, qpc=3, name="BridgeInputStatus",
                      properties=dict(Ticket=811, Owner=1, Error=0, SourceThread=55, SourceWindow=56, RemovalQpc=2))

        def run(*extra):
            # A game's own PCL and a wrong-process bridge event are not Carrier evidence.
            xml, packets = xml_trace(extra=[*extra, dict(post, pid=456), dict(relay, pid=123),
                                            dict(pid=456, tid=55, qpc=2, name="PCLStatsInput", properties={})])
            events, pcl = capture.decode(xml, dict(qpc_frequency=1000, session="test"), 123, source_pid=456)
            result = capture.analyze_reflex(header, rows, packets, events, pcl)
            self.assertEqual((result["counts"]["linked"], result["counts"]["inputs"]), (1, 1))
            json.dumps(result, allow_nan=False)
            return result["samples"][0], result["software_probe"]

        old = dict(relay, properties={k: v for k, v in relay["properties"].items() if k != "RemovalQpc"})
        for evidence in ((post, relay), (post, old, status, status)):
            sample, summary = run(*evidence)
            self.assertEqual(sample["removal"]["source_thread"], 55)
            self.assertEqual(sample["segments_ms"], dict(probe_to_source_remove=1, source_remove_to_capture=1,
                                                         capture_to_marker8=2, marker8_to_base=39,
                                                         first_generated_to_base=20))
            self.assertEqual(summary["segments_ms"]["probe_to_source_remove"]["mean_ms"], 1)
            self.assertEqual(summary["removal_unavailable"], {})

        def changed(event, **fields):
            return dict(event, properties=dict(event["properties"], **fields))

        for evidence in ((post, old), (post, relay, relay), (post, relay, changed(status, RemovalQpc=3)),
                         (post, changed(relay, Flags=0)), (post, changed(relay, Ticket=812)),
                         (post, changed(relay, SourceWindow=57)), (post, changed(relay, RemovalQpc=4)),
                         (post, changed(relay, RemovalQpc=1)), (post, changed(relay, Foreground=0)),
                         (post, old, changed(status, SourceThread=99)), (changed(post, Posted=0), relay),
                         (post, dict(relay, pid=555)), (dict(post, tid=23), relay), (post, post, relay)):
            sample, summary = run(*evidence)
            self.assertIsNone(sample["removal"])
            self.assertIsNone(sample["segments_ms"]["probe_to_source_remove"])
            self.assertIsNone(summary["segments_ms"]["source_remove_to_capture"]["p50_ms"])
            self.assertEqual(sample["segments_ms"]["capture_to_marker8"], 2)
            self.assertEqual(summary["removal_unavailable"], {sample["removal_unavailable"]: 1})

    def test_bounded_mock_capture_writes_receipt_and_closes_handles(self):
        self.append(self.rows[:-1])
        launch = dict(ProcessId=20, ExecutablePath=str(self.exe), ParentProcessId=10,
                      CommandLine=f'"{self.exe}" --session 12')
        closed = []
        def hold(stack, pid, path):
            stack.callback(closed.append, pid)
            return lambda: (123 if pid == 10 else 124, 0)

        def start(command, **kwargs):
            kwargs["stdout"].write(wire(packet(4) + packet(5) + packet(15)).encode("ascii"))
            kwargs["stdout"].flush()
            child = Mock(pid=55, returncode=0)
            child.poll.return_value = None
            return child

        with patch.object(capture.desktop, "process_path", return_value=str(self.exe)), \
                patch.object(capture.desktop, "retain_process_lifetime", side_effect=hold), \
                patch.object(capture.runner, "process_inventory", return_value=[launch]), \
                patch.object(capture, "check_windows"), patch.object(capture, "retire_logger"), \
                patch.object(capture, "clock", side_effect=[1000, 11, 28, 129]), \
                patch.object(capture.subprocess, "Popen", side_effect=start):
            result = capture.capture(self.args)
        self.assertEqual(closed, [20, 10])
        self.assertTrue(result["ok"])
        self.assertEqual(result["presentmon"]["hardware"], 2)
        self.assertTrue(result["presentmon"]["tail_observed"])
        self.assertEqual((result["start_qpc"], result["end_qpc"]), (28, 128))
        self.assertEqual(json.loads((self.args.output / "capture.json").read_text(encoding="utf-8")), result)
        with self.assertRaises(ValueError):
            capture.capture(self.args)

    def runner_fixture(self, run=None):
        run = run or self.root / "game-test"
        run.mkdir(parents=True)
        source = dict(pid=10, created=123, path=str(self.root / "game.exe"), hwnd=41)
        output = dict(pid=20, created=124, path=str(self.exe), hwnd=42)
        child = dict(pid=20, created=124, path=str(self.exe), source_pid=10, source_hwnd=41, generation=1, api="dx9")
        policy = dict(executable=str(self.exe), api="dx9", source_bits=32, hashes={str(self.exe): "abc"},
                      trace_prefix=dict(exists=False))
        script = Path(capture.__file__).resolve()
        capture.write_json(run / "target.json", dict(capture_script=str(script), capture_script_sha256=capture.runner.sha(script),
                          carrier=policy, capture_hold_seconds=60, executable=source["path"]))
        capture.write_json(run / "source-manifest.json", dict(target_sha256=capture.runner.sha(run / "target.json")))
        capture.write_json(run / "owned-process.json", source)
        capture.write_json(run / "capture-ready.json", dict(automatic_foreground=True, identity=source, pid=10,
                          time=capture.runner.stamp(), carrier=child))
        capture.write_json(run / "carrier-process.json", dict(source=source, carrier=child, carrier_modules=policy["hashes"]))
        result = dict(ok=True, source=source, output=output, session=dict(HEADER, api=0x9000),
                      start_qpc=1000, end_qpc=11000, reflex=dict(status="insufficient_evidence", counts=dict(linked=0)))
        return run, result

    def protected_fixture(self):
        root = self.root / "tmp" / "deployment"
        self.exe = root / "NR-Nexus-Carrier/nexus-carrier.exe"
        self.exe.parent.mkdir(parents=True)
        run, result = self.runner_fixture(root / "game-test/trial")
        candidate = self.root / "build/dev-control/Release"
        frontend = root / "renodx-dlss5-bridge.addon32"
        addon = self.exe.with_name("renodx-dlss5.addon64")
        self.exe.with_name("ReShade.ini").write_text("[RenoDX.DLSS5]\n", encoding="utf-8")
        hashes = {}
        for staged, original in ((frontend, candidate / "bridge" / frontend.name),
                                 (self.exe, candidate / "bridge" / self.exe.name), (addon, candidate / addon.name),
                                 (self.exe.parent / capture.MONITOR, candidate / capture.MONITOR)):
            # Only synthetic module identities inside this test's private temporary directory.
            original.parent.mkdir(parents=True, exist_ok=True)
            staged.parent.mkdir(parents=True, exist_ok=True)
            original.write_bytes(staged.name.encode("ascii"))
            staged.hardlink_to(original)
            hashes[str(staged)] = capture.runner.sha(original)
        target = capture.read(run / "target.json")
        target.update(bridge_root=str(root), candidate_dir=str(candidate), game="portal2")
        target["carrier"].update(hashes=hashes, frontend=str(frontend), addon=addon.name, game_sha256="game")
        capture.write_json(run / "target.json", target)
        capture.write_json(run / "source-manifest.json", dict(target_sha256=capture.runner.sha(run / "target.json")))
        mapped = capture.read(run / "carrier-process.json")
        mapped.update(game_sha256="game", source_modules={str(frontend): hashes[str(frontend)]},
                      carrier_modules={str(p): hashes[str(p)] for p in (self.exe, addon)})
        capture.write_json(run / "carrier-process.json", mapped)
        ready = capture.read(run / "capture-ready.json")
        capture.write_json(run / "capture-ready.json", dict(ready, foreground=ready["identity"]))
        owner = dict(schema="nr-nexus-test-output/1", runId="root", ownerPid=101, status="Running",
                     entry=str(self.root / "tools/game-test/bridge_deploy.ps1"),
                     fixtureExecutable=str(self.exe.relative_to(root)))
        capture.write_json(root / "artifact-lifecycle.json", owner)
        capture.write_json(run / "artifact-lifecycle.json", dict(schema=owner["schema"], ownerPid=os.getppid(),
                           runId="trial", status="Running", artifactKind="protected-game-capture"))
        capture.write_json(run / "automatic-capture-process.json", dict(pid=os.getpid(), script=target["capture_script"],
                           sha256=target["capture_script_sha256"]))
        capture.write_json(root / "bridge-inputs.json", dict(runId="root", game="portal2", control="bridge",
                           candidate=str(candidate), sourceBits=32, devControl=True,
                           sha256={Path(k).relative_to(root).as_posix(): v.upper() for k, v in hashes.items()}))
        capture.write_json(root / "bridge-deployment.json", dict(schema="nr-nexus-bridge-deploy/1", phase="deployed",
                           runId="root", game="portal2", control="bridge", executable=target["executable"], exeSha256="game"))
        plan = root / "bridge-hot-settings.json"
        capture.write_json(plan, dict(schema="nr-nexus-bridge-hot/1", seconds=10,
                           hot_settings=["1:NRUnifiedDLSSSR=1", "8:NRUnifiedDLSSSR=0"]))
        self.enterContext(patch.dict(os.environ, {capture.ProtectedHot.variable: capture.runner.sha(plan).upper()}))
        self.enterContext(patch.object(capture.runner, "ROOT", self.root))
        return run, result, plan

    def test_protected_hot_runner_keeps_ten_seconds_and_reflex_with_sealed_plan(self):
        run, result, plan = self.protected_fixture()

        def measure(args):
            self.assertEqual((args.seconds, args.dev, args.reflex, args.warmup_frames), (10, "required", True, 30))
            self.assertEqual(list(args.hot_settings), capture.read(plan)["hot_settings"])
            result["hot_settings"] = capture.hot_schedule(args.hot_settings, args.seconds)
            for event in result["hot_settings"]:
                event["readback_qpc"] = result["start_qpc"] + event["offset_ms"] + 30
            capture.check_hot_fixture(args, args.output, result)
            self.assertEqual(result["hot_settings_sha256"], capture.runner.sha(plan))
            return result

        with patch.object(capture, "capture", side_effect=measure), patch.object(capture, "check_windows"):
            capture.capture_runner(run)
        self.assertTrue(capture.runner.capture_complete(run, 10))

    def test_protected_hot_requires_new_dev_deployment_original_capture_and_loaded_modules(self):
        run, result, plan = self.protected_fixture()
        root = plan.parent
        for path, change in ((root / "artifact-lifecycle.json", dict(entry="other.ps1")),
                             (root / "artifact-lifecycle.json", dict(fixtureExecutable="installed.exe")),
                             (run / "artifact-lifecycle.json", dict(status="Failed")),
                             (run / "automatic-capture-process.json", dict(pid=0)),
                             (root / "bridge-inputs.json", dict(installedLayout={})),
                             (root / "bridge-inputs.json", dict(devControl=False)),
                             (root / "bridge-inputs.json", dict(candidate=str(root))),
                             (root / "bridge-deployment.json", dict(runId="stale")),
                             (root / "bridge-deployment.json", dict(phase="restored")),
                             (run / "carrier-process.json", dict(source_modules={})),
                             (run / "carrier-process.json", dict(carrier_modules={str(self.exe): capture.runner.sha(self.exe)})),
                             (run / "capture-ready.json", dict(foreground=dict(result["source"], hwnd=99)))):
            with self.subTest(file=path.name, change=change), patch.object(capture, "capture") as collect:
                original = capture.read(path)
                capture.write_json(path, dict(original, **change))
                with self.assertRaises(RuntimeError):
                    capture.capture_runner(run)
                collect.assert_not_called()
                capture.write_json(path, original)
        candidate = self.root / "build/dev-control/Release/bridge/nexus-carrier.exe"
        candidate.unlink()
        candidate.write_bytes(self.exe.read_bytes())
        with patch.object(capture, "capture") as collect, self.assertRaisesRegex(RuntimeError, "candidate"):
            capture.capture_runner(run)
        collect.assert_not_called()
        self.assertFalse((run / "capture-complete.json").exists())

    def test_protected_hot_rejects_missing_or_changed_plan_even_with_well_formed_schedule(self):
        run, _, plan = self.protected_fixture()
        original = capture.read(plan)
        with patch.object(capture, "capture") as collect:
            with patch.dict(os.environ):
                del os.environ[capture.ProtectedHot.variable]
                with self.assertRaises(ValueError):
                    capture.capture_runner(run)
            capture.write_json(plan, dict(original, hot_settings=["1:NRUnifiedDLSSSR=0"]))
            with self.assertRaises(ValueError):
                capture.capture_runner(run)
            for change in (dict(seconds=9), dict(seconds=10.0), dict(hot_settings=[]), dict(hot_settings=["1:unknown=1"]),
                           dict(schema="other"), dict(extra=True), dict(hot_settings=["10:NRUnifiedDLSSSR=1"])):
                capture.write_json(plan, dict(original, **change))
                with self.subTest(change=change), patch.dict(os.environ, {capture.ProtectedHot.variable: capture.runner.sha(plan)}), \
                        self.assertRaises(ValueError):
                    capture.capture_runner(run)
            plan.unlink()
            with self.assertRaises(FileNotFoundError):
                capture.capture_runner(run)
            collect.assert_not_called()

    def test_protected_hot_rechecks_original_foreground_and_approval_at_each_transport(self):
        run, result, plan = self.protected_fixture()
        binding = capture.runner_binding(run, result["source"])
        protected = capture.ProtectedHot(run, binding)
        result["hot_settings"] = capture.hot_schedule(protected.entries, 10)
        feed = SimpleNamespace(hz=1000, epoch=1, observation=None)
        with patch.object(capture, "Client"), patch.object(capture.desktop, "require_foreground") as focus:
            schedule = capture.HotSchedule(result, feed, Mock(), 11000, protected=protected)
            schedule.guard = Mock(return_value=(2000, dict(display_epoch=1, sequence=30)))
            schedule.journal("dev_control_request", request=dict(op="set", id="first"))
            schedule.index = 1
            focus.side_effect = RuntimeError("foreground")
            with self.assertRaisesRegex(RuntimeError, "foreground"):
                schedule.journal("dev_control_request", request=dict(op="set", id="second"))
            self.assertEqual(focus.call_count, 2)
            self.assertEqual(focus.call_args.args[0], result["source"])
            focus.side_effect = None
            ini = self.exe.with_name("ReShade.ini")
            ini.write_text("[INSTALL]\nBasePath=..\n", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "redirects"):
                schedule.journal("dev_control_request", request=dict(op="set", id="second"))
            ini.write_text("[RenoDX.DLSS5]\n", encoding="utf-8")
            alias = ini.with_suffix(".alias")
            alias.hardlink_to(ini)
            with self.assertRaisesRegex(ValueError, "independent"):
                schedule.journal("dev_control_request", request=dict(op="set", id="second"))
            alias.unlink()
            plan.write_bytes(plan.read_bytes() + b" ")
            with self.assertRaisesRegex(RuntimeError, "authorization changed"):
                schedule.journal("dev_control_request", request=dict(op="set", id="second"))
            self.assertNotIn("sent_qpc", schedule.events[1])

    def test_runner_uses_actual_announced_child_and_reports_missing_reflex_samples(self):
        run, result = self.runner_fixture()
        with patch.object(capture, "capture", return_value=result) as collect, patch.object(capture, "check_windows"), \
                patch.object(capture.sys, "argv", [capture.__file__, str(run)]):
            capture.main()
        args, = collect.call_args.args
        self.assertEqual((args.source_pid, args.source_created, args.generation, args.binding["child"]["created"]),
                         (10, 123, 1, 124))
        self.assertEqual((args.output, args.dev, args.seconds, args.reflex), (run / "carrier-capture", "required", 10, True))
        self.assertTrue(capture.runner.capture_complete(run, 10))
        self.assertEqual(capture.read(run / "capture-complete.json")["reflex_status"], "insufficient_evidence")

    def test_extended_warmup_only_for_manifest_bound_portal_laser_scenes(self):
        run, result = self.runner_fixture()
        target = capture.read(run / "target.json")
        for game, scene, seconds in (("portal2", "laser-intro", 6), ("portal2-vulkan", "laser-intro", 6),
                                     ("portal2", "window", 0), ("portal2-vulkan", "window", 0),
                                     ("other", "laser-intro", 0)):
            capture.write_json(run / "target.json", dict(target, game=game, steam_scene=scene))
            capture.write_json(run / "source-manifest.json", dict(target_sha256=capture.runner.sha(run / "target.json")))
            with self.subTest(game=game, scene=scene):
                binding = capture.runner_binding(run, result["source"])
                self.assertEqual(binding["stable_seconds"], seconds)
        capture.write_json(run / "target.json", dict(target, game="portal2", steam_scene="laser-intro"))
        with self.assertRaisesRegex(RuntimeError, "target changed"):
            capture.runner_binding(run, result["source"])

    def test_runner_never_completes_on_changed_generation_child_or_window(self):
        run, result = self.runner_fixture()
        original = capture.read(run / "capture-ready.json")
        for field in ("pid", "generation", "created", "source_hwnd"):
            ready = dict(original, carrier=dict(original["carrier"], **{field: 99}))
            capture.write_json(run / "capture-ready.json", ready)
            with patch.object(capture, "capture") as collect, self.assertRaises(RuntimeError):
                capture.capture_runner(run)
            collect.assert_not_called()
        capture.write_json(run / "capture-ready.json", original)
        for bad in (dict(result, output=dict(result["output"], created=125)), dict(result, end_qpc=1000),
                    dict(result, session=dict(result["session"], source_window=75))):
            with patch.object(capture, "capture", return_value=bad), patch.object(capture, "check_windows"), \
                    self.assertRaises(RuntimeError):
                capture.capture_runner(run)
        self.assertFalse((run / "capture-complete.json").exists())

    def test_interrupted_runner_reaps_only_paired_session(self):
        run, result = self.runner_fixture()
        out = run / "carrier-capture"
        work = out / "work"
        work.mkdir(parents=True)
        (work / "vfg-trace-intent.json").touch()
        token = uuid.uuid4()
        capture.write_json(out / "owner.json", {k: result[k] for k in ("source", "output", "session")})
        capture.write_json(out / "collector.json", dict(pid=20, child=55, session_id=str(token), child_created=200,
                                                       executable=str(self.exe.parent / capture.MONITOR)))
        with patch.object(capture.vfg_capture, "ensure_trace_stopped") as etw, \
                patch.object(capture.desktop, "wait_exit", return_value=True) as wait, \
                patch.object(capture, "retire_logger") as retire:
            capture.ensure_runner_stopped(run, result["source"])
            etw.assert_called_once_with(work, result["output"])
            self.assertEqual(wait.call_args.args[0]["created"], 200)
            retire.assert_called_once_with(20, 55, token)
            capture.ensure_runner_stopped(run, result["source"])
            retire.assert_called_once()
            with self.assertRaises(RuntimeError):
                capture.ensure_runner_stopped(run, dict(result["source"], created=125))

    def test_profile_query_is_read_only_and_distinguishes_global_from_explicit_zero(self):
        active = []
        def create(handle):
            handle._obj.value = 5
            return 0
        def lookup(session, name, profile, application):
            self.assertEqual(application[0], 20492 | 4 << 16)
            if name.endswith("nexus-carrier.exe"):
                return -166
            profile._obj.value = 8
            return 0
        def read_global(session, profile):
            profile._obj.value = 7
            return 0
        def get(session, profile, identifier, setting):
            self.assertEqual(setting._obj.version, 12320 | 1 << 16)
            setting._obj.current[0] = (0 if profile.value == 8 else 116) if identifier == 0x10835002 else 0x08416747
            return 0
        functions = {0x0150E828: lambda: 0, 0xD22BDD7E: lambda: active.append("unload"),
                     0x0694D52E: create, 0xDAD9CFF8: lambda _: active.append("destroy"), 0x375DBD6B: lambda _: 0,
                     0xEEE566B2: lookup, 0x617BFF9F: read_global, 0x61CD6FD6: lambda *_: 0, 0x73BF8338: get}
        with patch.object(ct, "CDLL") as dll, patch.object(ct, "CFUNCTYPE", return_value=functions.__getitem__):
            dll.return_value.nvapi_QueryInterface.side_effect = lambda key: key
            result = capture.profiles(self.root / "game.exe", self.exe)
            dll.assert_called_once_with("nvapi64.dll", winmode=0x800)
        self.assertEqual(active, ["destroy", "unload"])
        self.assertEqual((result["source"]["scope"], result["source"]["fps"]["value"]), ("application", 0))
        self.assertEqual((result["carrier"]["scope"], result["carrier"]["fps"]["value"]), ("global", 116))
        self.assertEqual(result["global_profile"]["vsync"]["mode"], "off")


if __name__ == "__main__":
    unittest.main()
