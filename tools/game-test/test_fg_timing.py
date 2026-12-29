"""Synthetic checks for attribution boundaries used by the FG timing report."""
from _thread import interrupt_main
import hashlib
from io import StringIO
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
from threading import Event, Thread
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from xml.etree.ElementTree import ParseError

import fg_timing as timing


def event(line, qpc, provider, event_id, **fields):
    return dict(line=line, qpc=qpc, provider=provider, id=event_id, pid=12, tid=34, **fields)


class TimingTests(unittest.TestCase):
    def fixture(self):
        rows = [event(1, 100, "d3d12", 139, queue=60, lists=[70]),
                event(2, 102, "dxgkrnl", 178, context=80, sequence=90, packet_type=0),
                event(3, 105, "d3d12", 140, queue=60, lists=[70]),
                event(4, 112, "dxgkrnl", 180, context=81, sequence=90, packet_type=0),
                event(5, 120, "dxgkrnl", 180, context=80, sequence=90, packet_type=0)]
        trace = dict(rows=rows, valid=True, header=dict(qpc_frequency=1_000_000_000))
        fact = dict(thread_id=34, queue=60, list=70, execute_entry_ns=99, execute_return_ns=106,
                    first_submission=True, submission_index=0, signal_succeeded=True)
        return trace, fact

    def test_exact_execute_and_packet_context(self):
        trace, fact = self.fixture()
        result = timing.relate_submission(trace, timing.execute_batches(trace), fact)
        self.assertEqual(result["status"], "batch_retired")
        self.assertEqual(result["batch_retired_qpc"], 120)
        self.assertEqual(result["packets"][0]["retire_line"], 5)

    def test_ambiguous_execute_and_loss_never_supply_retirement(self):
        trace, fact = self.fixture()
        batches = timing.execute_batches(trace)
        self.assertEqual(timing.relate_submission(trace, batches + batches, fact)["status"], "native_execute_not_unique")
        trace["valid"] = False
        result = timing.relate_submission(trace, batches, fact)
        self.assertEqual(result["status"], "trace_loss_or_incomplete")
        self.assertNotIn("batch_retired_qpc", result)

    def test_signal_failure_and_later_replay_do_not_repair_first_proof(self):
        trace, fact = self.fixture()
        fact["signal_succeeded"] = False
        result = timing.relate_submission(trace, timing.execute_batches(trace), fact)
        self.assertFalse(result["signal_succeeded"])
        self.assertEqual(result["batch_retired_qpc"], 120)
        fact.update(execute_entry_ns=130, execute_return_ns=150, first_submission=False, submission_index=1)
        replay = timing.relate_submission(trace, timing.execute_batches(trace), fact)
        self.assertEqual(replay["status"], "native_execute_not_unique")
        self.assertFalse(replay["first_submission"])

    def test_missing_packet_retirement_remains_unknown(self):
        trace, fact = self.fixture()
        trace["rows"].pop()
        result = timing.relate_submission(trace, timing.execute_batches(trace), fact)
        self.assertEqual(result["status"], "batch_retirement_unproven")
        self.assertIsNone(result["batch_retired_qpc"])

    def test_sr_gaps_and_new_sources_are_distinct(self):
        frames = [dict(source_handle=1, source_generation=1, source_sequence=sequence,
                       phase="phase", delivery="per_frame", sr_result=1, sr_success_ns=ns,
                       source_gpu="complete", nr_gpu=None)
                  for sequence, ns in ((1, 100_000_000), (2, 140_000_000), (4, 190_000_000))]
        result = timing.source_metrics(dict(frames=frames))["phase"]
        self.assertEqual(result["successful_sr_interval_ms"]["n"], 1)
        self.assertEqual(result["successful_sr_fps"], 25)
        frames[-1]["source_handle"] = 2
        with self.assertRaisesRegex(ValueError, "one successful-SR"):
            timing.source_metrics(dict(frames=frames))

    def test_sdk_window_discards_partial_prefix(self):
        phase = dict(sdk_intervals=[
            "context=ab seconds=5.0 application_presents=200 status_samples=200 displayed_frames=800 sdk_fg_enabled=1",
            "context=ab seconds=5.0 application_presents=125 status_samples=125 displayed_frames=500 sdk_fg_enabled=1"])
        result = timing.sdk_metrics(phase)
        self.assertEqual(result["complete_intervals"], 1)
        self.assertEqual(result["application_fps"], 25)
        self.assertEqual(result["sdk_queued_fps"], 100)

    def test_sdk_partial_status_is_not_a_full_output_rate_or_multiplier(self):
        line = "context=ab seconds=5.0 application_presents=125 status_samples=100 displayed_frames=400 sdk_fg_enabled=1"
        result = timing.sdk_metrics(dict(sdk_intervals=[line, line]))
        self.assertFalse(result["status_covers_all_applications"])
        self.assertIsNone(result["sdk_queued_fps"])
        self.assertIsNone(result["sdk_outputs_per_application"])
        self.assertEqual(result["sdk_outputs_per_status_sample"], 4)
        self.assertEqual(result["interval_end_enabled"], [1])
        self.assertNotIn("all_complete_intervals_enabled", result)

    def test_display_window_requires_present_and_display_in_same_phase(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="fg-timing-display-", dir=root / "tmp") as name:
            path = Path(name) / "display.csv"
            path.write_text(
                "ProcessID,QPCTime,SwapChainAddress,Dropped,msUntilDisplayed,msInPresentAPI,PresentMode\n"
                "12,900000,0x1,0,20,0.1,Independent Flip\n"
                "12,1000000,0x1,0,5,0.1,Independent Flip\n"
                "12,1050000,0x1,0,10,0.1,Independent Flip\n"
                "12,1100000,0x1,0,5,0.1,Independent Flip\n"
                "12,1200000,0x1,1,,0.1,Independent Flip\n"
                "12,1300000,0x1,0,21,0.1,Independent Flip\n"
                "12,1400000,0x1,0,10,0.1,Independent Flip\n"
                "12,1100000,0x2,0,5,0.1,Composed Flip\n"
                "99,1100000,0x1,0,7,0.1,Independent Flip\n", encoding="utf-8")
            first = dict(start=dict(ns=100_000_000), end=dict(ns=150_000_000))
            result = timing.display_metrics(path, first, 10_000_000, 12)
            self.assertEqual(result["0x1"]["present_events"], 6)
            self.assertEqual(result["0x1"]["displayed_events_outside_phase"], 2)
            self.assertEqual(result["0x1"]["displayed_event_timestamps"], 2)
            self.assertEqual(result["0x1"]["displayed_event_interval_ms"]["p99"], 10)
            self.assertEqual(result["0x2"]["displayed_events_outside_phase"], 0)
            self.assertEqual(result["0x2"]["displayed_event_timestamps"], 1)
            self.assertIsNone(result["0x2"]["displayed_event_fps"])
            later = dict(start=dict(ns=150_000_000), end=dict(ns=200_000_000))
            self.assertEqual(timing.display_metrics(path, later, 10_000_000, 12), {})

    def test_documented_status_receipt_runs_through_cli_and_checks_pid(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="fg-timing-", dir=root / "tmp") as name:
            directory = Path(name)
            trace = directory / "trace.jsonl"
            trace.write_text("\n".join(json.dumps(row) for row in (
                dict(type="header", pid=12, qpc_frequency=10_000_000),
                dict(type="end", stop_win32=0, process_win32=0, events_lost=0,
                     realtime_buffers_lost=0, log_buffers_lost=0, consumer_events_lost=0))) + "\n", encoding="utf-8")
            observation = dict(request_generation=1, state="stopped", reason="requested_stop",
                               source_frames=0, overflow=0, events=[])
            status = dict(ok=True, state=dict(pid=12, edit_reuse=dict(fg_observation=observation)))
            receipt = directory / "observation.json"
            receipt.write_text(json.dumps(status), encoding="utf-8")
            output = directory / "result.json"
            command = [sys.executable, "-B", timing.__file__, "--trace", str(trace),
                       "--observation", str(receipt), "--output", str(output)]
            result = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(output.read_text())["observations"]["sources"], [])
            status["state"]["pid"] = 13
            receipt.write_text(json.dumps(status), encoding="utf-8")
            command[-1] = str(directory / "wrong-process.json")
            failed = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn("different processes", failed.stderr)
            self.assertFalse((directory / "wrong-process.json").exists())

    def test_service_export_uses_captured_process_filename_and_hash(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="fg-timing-", dir=root / "tmp") as name:
            directory = Path(name)
            trace = directory / "trace.jsonl"
            trace.write_text("\n".join(json.dumps(row) for row in (
                dict(type="header", pid=12, qpc_frequency=10_000_000),
                dict(type="end", stop_win32=0, process_win32=0, events_lost=0,
                     realtime_buffers_lost=0, log_buffers_lost=0, consumer_events_lost=0))) + "\n", encoding="utf-8")
            service = directory / "present-service.json"
            service.write_text(json.dumps(dict(scope="xefg_single_backbuffer_service", status="terminal", events=[])), encoding="utf-8")
            phase = dict(pid=12, phases=[], service_export=dict(name="control-mask-12-123-1.json",
                         sha256=timing.hashlib.sha256(service.read_bytes()).hexdigest()))
            cadence = directory / "cadence.json"
            cadence.write_text(json.dumps(phase), encoding="utf-8")
            command = [sys.executable, "-B", timing.__file__, "--trace", str(trace), "--cadence", str(cadence),
                       "--service", str(service), "--output", str(directory / "valid.json")]
            result = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            phase["service_export"]["name"] = "control-mask-13-123-1.json"
            cadence.write_text(json.dumps(phase), encoding="utf-8")
            command[-1] = str(directory / "wrong-service.json")
            failed = subprocess.run(command, capture_output=True, text=True, timeout=10)
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn("different process", failed.stderr)
            self.assertFalse((directory / "wrong-service.json").exists())


class VfgTimingTests(unittest.TestCase):
    def attempt(self, qpc, sequence=2, phase=0, result=0, **overrides):
        fields = dict(PhysicalSwapChain=80, WindowGeneration=7, SourceEpoch=6, SourceSequence=sequence,
                      Phase=phase, Multiplier=4, ReferenceSequence=sequence - 1 if phase else 0,
                      HResult=result, PresentFlags=0, PresentBeginQpc=qpc - 1, PresentEndQpc=qpc + 3)
        fields.update(overrides)
        return dict(pid=12, tid=34, qpc=qpc + 4, fields={key: str(value) for key, value in fields.items()})

    def call(self, qpc, result=0, **overrides):
        fields = dict(pid=12, tid=34, swapchain=80)
        fields.update(overrides)
        return [dict(fields, id=42, qpc=qpc), dict(fields, id=43, qpc=qpc + 2, result=result)]

    def fixture(self):
        busy = 0x887a000a
        trace = dict(valid=True, qpc_frequency=1000, attempts=[self.attempt(100, sequence=1),
            self.attempt(110, phase=1, result=busy - (1 << 32), ImageReadyQpc=107),
            self.attempt(120, phase=1, ImageReadyQpc=107, ImageFence=91, ImageFenceValue=3,
                         ImageFenceCompletedAtPresent=4, InputFence=90, InputFenceValue=11),
            self.attempt(140, phase=2, ImageReadyQpc=139, PhaseFeedbackOrdinal=23),
            self.attempt(160, PhaseCloseQpc=155, SourceArrivalQpc=101, InputReadyAtCloseQpc=0,
                         LastWaitPhase=3, LastPhaseWaitWakeQpc=154,
                         BasePreparedQpc=156, BaseTargetFromArrivalUs=57000, BasePacingWaitUs=1000,
                             BalancedTailBaseProbeFromArrivalUs=56000,
                         PreviousPhaseReportedQpc=157, PreviousPhaseReportedOrdinal=24, BaseFeedbackProbes=1,
                         DeferredForPredecessorMask=8, SkippedForPredecessorMask=8,
                         InputFence=90, InputFenceValue=11, InputFenceCompletedAtClose=12, ReadyPhaseMaskAtClose=6,
                         ConsideredPhaseMask=14, SubmittedPhaseMaskAtClose=6, RemainingPhaseMaskAtClose=8,
                         PhaseCloseReason=4, PhaseDeadlineFromArrivalUs=54000, PhaseTargetFromArrivalUs=48000,
                         BusyPhaseMask=2, AcceptedPhaseMask=6, WorkerFinishedAtClose="true")],
            dxgi=self.call(100) + self.call(110, busy) + self.call(120) + self.call(140) + self.call(160))
        display = {(12, 80, qpc): [dict(Dropped="0", msUntilDisplayed="5.0")] for qpc in (100, 110, 120, 160)}
        display[12, 80, 140] = [dict(Dropped="1", msUntilDisplayed="")]
        return trace, display

    def sdk_fixture(self):
        trace, display = self.fixture()
        busy = 0x887a000a
        trace["attempts"].append(self.attempt(85, sequence=1, result=busy))
        trace["dxgi"] += self.call(85, busy)
        for row in trace["attempts"]:
            fields = row["fields"]
            fields.update(ModelGeneration="9", OutputGeneration="3", ColorVersion=fields["SourceSequence"])
            if fields["SourceSequence"] == "1":
                fields["WindowGeneration"] = "8"
        trace["sdk_runs"] = [dict(pid=12, tid=98, qpc=105, fields=dict(
            PhysicalSwapChain="80", ModelGeneration="9", SourceEpoch="6", ReferenceSequence="1",
            ReferenceColorVersion="1", SourceSequence="2", ColorVersion="2", Phase="1",
            RunBeginQpc="95", RunEndQpc="104", SdkResult="0"))]
        return trace, display

    def test_sdk_entry_and_result_are_independent_of_base_acceptance_and_display(self):
        trace, display = self.sdk_fixture()
        trace["sdk_runs"].append(dict(trace["sdk_runs"][0], qpc=110,
            fields=dict(trace["sdk_runs"][0]["fields"], Phase="2", RunBeginQpc="106", RunEndQpc="109", SdkResult="-1")))
        result = timing.reduce_vfg_timeline(trace, display)
        first, failed = result["sdk_runs"]
        self.assertEqual((first["run_begin_qpc"], first["run_end_qpc"], first["sdk_result"]), (95, 104, 0))
        self.assertEqual((first["reference_base_dxgi_begin_qpc"], first["reference_base_accept_qpc"],
                          first["reference_base_displayed_qpc"]), (100, 102, 105))
        self.assertEqual(first["reference_base_busy_attempts"], [dict(begin_qpc=85, end_qpc=87)])
        self.assertTrue(first["run_before_reference_accept"])
        self.assertFalse(failed["run_before_reference_accept"])
        self.assertEqual(failed["sdk_result"], -1)
        self.assertEqual(result["attempts"][3]["display_phase"], 1 / 3)
        trace["sdk_runs"][0]["fields"]["RunBeginQpc"] = "102"
        self.assertIsNone(timing.reduce_vfg_timeline(trace, display)["sdk_runs"][0]["run_before_reference_accept"])

    def test_sdk_join_requires_exact_source_pair_and_output_generation(self):
        for change in (dict(PhysicalSwapChain="81"), dict(ReferenceColorVersion="3", ColorVersion="4"),
                       dict(SourceEpoch="7"), dict(ModelGeneration="8")):
            with self.subTest(change=change):
                trace, display = self.sdk_fixture()
                trace["sdk_runs"][0]["fields"].update(change)
                run, = timing.reduce_vfg_timeline(trace, display)["sdk_runs"]
                self.assertNotIn("reference_base_accept_qpc", run)
        trace, display = self.sdk_fixture()
        trace["attempts"][-2]["fields"]["OutputGeneration"] = "4"
        run, = timing.reduce_vfg_timeline(trace, display)["sdk_runs"]
        self.assertNotIn("reference_base_accept_qpc", run)
        trace, display = self.sdk_fixture()
        trace["dxgi"] = [row for row in trace["dxgi"] if row["qpc"] != 87]
        run, = timing.reduce_vfg_timeline(trace, display)["sdk_runs"]
        self.assertNotIn("reference_base_accept_qpc", run)

    def test_old_submit_timing_and_lost_events_do_not_supply_sdk_entry(self):
        trace, display = self.sdk_fixture()
        trace["work"] = [dict(pid=12, tid=98, qpc=105,
            fields=dict(WindowGeneration="7", InputFence="90", InputFenceValue="11", Phase="1", SubmitBeginQpc="95"))]
        trace["valid"] = False
        self.assertEqual(timing.reduce_vfg_timeline(trace, display)["sdk_runs"], [])
        trace["valid"] = True
        del trace["sdk_runs"]
        self.assertEqual(timing.reduce_vfg_timeline(trace, display)["sdk_runs"], [])

    def test_trace_reader_collects_only_the_requested_process_sdk_events(self):
        def xml_event(provider, pid, qpc, task, fields, event_id=0):
            data = "".join(f'<Data Name="{name}">{value}</Data>' for name, value in fields.items())
            return (f'<Event><System><Provider Guid="{provider}"/><EventID>{event_id}</EventID><Opcode>0</Opcode>'
                    f'<Execution ProcessID="{pid}" ThreadID="98"/><TimeCreated RawTime="{qpc}"/></System>'
                    f'<EventData>{data}</EventData><RenderingInfo><Task>{task}</Task></RenderingInfo></Event>')

        fixture, _ = self.sdk_fixture()
        fields = fixture["sdk_runs"][0]["fields"]
        header = xml_event(timing.ETW_TRACE_PROVIDER, 0, 10, "", dict(
            PerfFreq=1000, ReservedFlags=1, EventsLost=0, BuffersLost=0, StartTime=1, EndTime=2))
        xml = '<Events xmlns="http://schemas.microsoft.com/win/2004/08/events/event">' + header
        xml += xml_event(timing.VFG_PROVIDER, 13, 105, "StandaloneVfgSdkRun", fields)
        xml += xml_event(timing.VFG_PROVIDER, 12, 105, "StandaloneVfgSdkRun", fields)
        xml += xml_event(timing.VFG_PROVIDER, 12, 106, "SceneConsumer", dict(Consumer='sr', Sequence=7))
        xml += xml_event(timing.VFG_PROVIDER, 12, 106, "SceneLayerDx11Take", dict(ApplicationColor=41, FirstTarget=42))
        xml += xml_event(timing.VFG_PROVIDER, 12, 106, "SceneLayerDx12Take", dict(Sequence=7, Origin=4, Candidate=43, Handoff=44))
        xml += xml_event(timing.VFG_PROVIDER, 12, 107, "SceneLayerStagedProbe", dict(Sequence=7, Reason="quiet"))
        xml += xml_event(timing.VFG_PROVIDER, 12, 108, "StandaloneFsrGenerate", dict(Sequence=7, Hudless=44, SdkResult=0))
        xml += xml_event(timing.DXGI_PROVIDER, 12, 112, "", dict(pIDXGISwapChain="0x50", Flags=0), 55)
        xml += xml_event(timing.DXGI_PROVIDER, 12, 116, "", dict(Result=0), 56)
        xml += xml_event(timing.VFG_PROVIDER, 12, 119, "Dx11OrdinaryApplicationPresent", dict(
            Window=41, Frontend=80, Generation=5, SourceEpoch=5, SourceSequence=7, EntryQpc=110, ReturnQpc=118))
        xml += xml_event(timing.VFG_PROVIDER, 13, 107, "SceneConsumer", dict(Consumer='nr', Sequence=7)) + '</Events>'
        trace = timing.read_vfg_trace(StringIO(xml), 12)
        self.assertFalse(trace['scene_events'])
        self.assertFalse(trace['application'])
        scene = timing.read_vfg_trace(StringIO(xml), 12, include_scene=True)
        receipt, take, take12, probe, generated = scene['scene_events']
        ordinary, = scene['application']
        self.assertEqual(ordinary["task"], "Dx11OrdinaryApplicationPresent")
        self.assertEqual(ordinary["fields"], dict(Window="41", Frontend="80", Generation="5", SourceEpoch="5",
            SourceSequence="7", EntryQpc="110", ReturnQpc="118", OwnerEnterQpc="112", OwnerReturnQpc="116", Result="0"))
        self.assertEqual(receipt['fields'], dict(Consumer='sr', Sequence='7'))
        self.assertEqual(take['fields'], dict(ApplicationColor='41', FirstTarget='42'))
        self.assertEqual(take12['fields'], dict(Sequence='7', Origin='4', Candidate='43', Handoff='44'))
        self.assertEqual(probe['fields'], dict(Sequence='7', Reason='quiet'))
        self.assertEqual(generated['fields'], dict(Sequence='7', Hudless='44', SdkResult='0'))
        self.assertTrue(trace["valid"])
        run, = timing.reduce_vfg_timeline(trace)["sdk_runs"]
        self.assertEqual((run["pid"], run["tid"], run["run_begin_qpc"], run["sdk_result"]), (12, 98, 95, 0))

    def test_ordinary_dx11_requires_one_accepted_call_and_no_wrapped_present(self):
        turn = dict(pid=12, tid=34, qpc=120, task="Dx11OrdinaryApplicationPresent",
                    fields=dict(Window="41", Frontend="80", Generation="5", SourceEpoch="5",
                                SourceSequence="7", EntryQpc="100", ReturnQpc="119"))
        call = self.call(110, flags=0)
        match, = timing.ordinary_dx11_presents([turn], call + self.call(105, flags=0, swapchain=81), [])
        self.assertEqual(match["fields"]["OwnerEnterQpc"], "110")
        for calls in [[], call[:1], call[1:], call + self.call(115, flags=0), self.call(110, flags=1),
                      self.call(110, flags=0, result=1), self.call(110, flags=0, result=0x887a000a),
                      self.call(99, flags=0), self.call(118, flags=0), self.call(110, flags=0, tid=35),
                      self.call(110, flags=0, pid=13), self.call(110, flags=0, swapchain=81)]:
            with self.subTest(calls=calls):
                self.assertFalse(timing.ordinary_dx11_presents([turn], calls, []))
        self.assertFalse(timing.ordinary_dx11_presents([turn, turn], call, []))
        frontend = dict(pid=12, tid=34, qpc=115, task="Dx11ApplicationPresent")
        self.assertFalse(timing.ordinary_dx11_presents([turn], call, [frontend]))
        self.assertFalse(timing.ordinary_dx11_presents([dict(turn, fields=dict(turn["fields"], SourceSequence="0"))], call, []))

    def test_retry_acceptance_display_and_phase_stay_separate(self):
        trace, display = self.fixture()
        display[12, 80, 120][0]["msUntilRenderComplete"] = "1.0"
        display[12, 80, 160][0]["msUntilRenderComplete"] = "9.0"
        result = timing.reduce_vfg_timeline(trace, display)
        before, busy, first, dropped, after = result["attempts"]
        self.assertEqual(result["dxgi_acceptance_counts"], dict(accepted=4, busy=1))
        self.assertEqual(result["display_counts"], dict(displayed=3, unknown=1, dropped=1))
        self.assertEqual((before["displayed_qpc"], first["displayed_qpc"], after["displayed_qpc"]), (105, 125, 165))
        self.assertEqual(first["display_phase"], 1 / 3)
        self.assertEqual(first["presentmon_render_complete_qpc"], 121)
        self.assertIsNone(after["presentmon_render_complete_qpc"])
        self.assertIsNone(before["presentmon_render_complete_qpc"])
        self.assertEqual(first["image_ready_qpc"], busy["image_ready_qpc"])
        self.assertEqual(dropped["dxgi_acceptance"], "accepted")
        self.assertIsNone(dropped["displayed_qpc"])
        self.assertIsNone(busy["displayed_qpc"])
        self.assertEqual(after["input_fence_at_close"], "reached")
        self.assertEqual((first["input_fence"], first["input_fence_value"]), (90, 11))
        self.assertEqual((after["input_fence"], after["input_fence_completed_at_close"]), (90, 12))
        self.assertIsNone(first["input_fence_completed_at_close"])
        self.assertEqual((first["image_fence"], first["image_fence_value"], first["image_fence_completed_at_present"]), (91, 3, 4))
        self.assertEqual(after["phase_close_reason"], "deadline")
        self.assertEqual((after["considered_phase_mask"], after["submitted_phase_mask_at_close"],
                          after["remaining_phase_mask_at_close"]), (14, 6, 8))
        self.assertEqual((after["phase_target_from_arrival_us"], after["phase_deadline_from_arrival_us"]), (48000, 54000))
        self.assertIsNone(before["phase_close_reason"])
        self.assertIsNone(after["input_cpu_observed_at_close_qpc"])
        self.assertNotIn("input_gpu_completed_qpc", after)
        self.assertEqual(after["busy_phase_mask"], 2)
        self.assertEqual(after["source_arrival_qpc"], 101)
        self.assertEqual((after["base_prepared_qpc"], after["base_target_from_arrival_us"],
                          after["base_pacing_wait_us"], after["previous_phase_reported_qpc"]), (156, 57000, 1000, 157))
        self.assertEqual(after["balanced_tail_base_probe_from_arrival_us"], 56000)
        self.assertNotIn("balanced_tail_base_probe_from_arrival_us", first)
        self.assertEqual((after["previous_phase_reported_ordinal"], after["base_feedback_probes"],
                          dropped["phase_feedback_ordinal"]), (24, 1, 23))
        self.assertEqual((after["deferred_for_predecessor_mask"], after["skipped_for_predecessor_mask"]), (8, 8))
        self.assertTrue(after["worker_finished_at_close"])
        self.assertIsNone(before["busy_phase_mask"])

    def test_queued_gpu_release_requires_the_same_fence_and_success(self):
        trace, display = self.fixture()
        trace["attempts"][2]["fields"].update(SourceArrivalQpc="101", QueuedPresentFence="66",
                                             QueuedPresentFenceValue="6", QueuedPresentTargetFromArrivalUs="20000")
        trace["pacing"] = [dict(pid=12, qpc=qpc, fields=dict(Fence=str(fence), Value=str(value), HResult=str(result), Forced=forced))
                           for qpc, fence, value, result, forced in (
                               (99, 66, 6, 0, "false"), (114, 65, 8, 0, "false"), (118, 66, 6, 1, "false"),
                               (122, 66, 7, 0, "true"))]
        phase = timing.reduce_vfg_timeline(trace, display)["attempts"][2]
        self.assertEqual((phase["queued_present_fence"], phase["queued_present_fence_value"]), (66, 6))
        self.assertEqual(phase["queued_present_target_from_arrival_us"], 20000)
        self.assertEqual(phase["queued_present_release_qpc"], 122)
        self.assertTrue(phase["queued_present_release_forced"])

    def test_worker_timing_can_arrive_after_base_and_requires_the_same_fence(self):
        trace, display = self.fixture()
        worker_fields = dict(WindowGeneration="7", InputFence="90", InputFenceValue="11",
                             Phase="3", PhasePublishedQpc="156", SubmitBeginQpc="147", CudaObservedQpc="153",
                             InputPackedOnCopyQueue="true", FirstPhaseCalibration="false")
        trace["work"] = [dict(pid=12, tid=99, qpc=169, fields=worker_fields),
                         dict(pid=12, tid=99, qpc=170, fields=dict(worker_fields, InputFence="89"))]
        after = timing.reduce_vfg_timeline(trace, display)["attempts"][-1]
        self.assertEqual((after["last_wait_phase"], after["last_phase_wait_wake_qpc"]), (3, 154))
        self.assertEqual([work["PhasePublishedQpc"] for work in after["worker_phases"]], [156])
        self.assertEqual(after["worker_phases"][0]["CudaObservedQpc"], 153)
        self.assertIs(after["worker_phases"][0]["InputPackedOnCopyQueue"], True)
        self.assertIs(after["worker_phases"][0]["FirstPhaseCalibration"], False)
        worker_fields["InputPackedOnCopyQueue"] = "false"
        worker_fields["FirstPhaseCalibration"] = "true"
        after = timing.reduce_vfg_timeline(trace, display)["attempts"][-1]
        self.assertIs(after["worker_phases"][0]["InputPackedOnCopyQueue"], False)
        self.assertIs(after["worker_phases"][0]["FirstPhaseCalibration"], True)
        trace["valid"] = False
        self.assertNotIn("worker_phases", timing.reduce_vfg_timeline(trace, display)["attempts"][-1])

    def test_no_online_pixel_witness_preserves_readiness_acceptance_and_display(self):
        trace, display = self.fixture()
        trace["attempts"][2]["fields"]["OnlinePixelWitnessAvailable"] = "false"
        trace["attempts"][-1]["fields"]["OnlinePixelWitnessAvailable"] = "0"
        trace["work"] = [dict(pid=12, tid=99, qpc=170, fields=dict(
            WindowGeneration="7", InputFence="90", InputFenceValue="11", Phase="1",
            CudaObservedQpc="104", OutputReadableQpc="106", PhasePublishedQpc="107",
            OnlinePixelWitnessAvailable="false"))]

        historical, _, image, dropped, base = timing.reduce_vfg_timeline(trace, display)["attempts"]
        self.assertIsNone(historical["online_pixel_witness_available"])
        self.assertIs(image["online_pixel_witness_available"], False)
        self.assertEqual((image["image_ready_qpc"], image["dxgi_acceptance"], image["displayed_qpc"]),
                         (107, "accepted", 125))
        self.assertEqual((dropped["dxgi_acceptance"], dropped["display_status"]), ("accepted", "dropped"))
        self.assertIs(base["online_pixel_witness_available"], False)
        self.assertIsNone(base["duplicate_phase_mask_at_close"])
        self.assertEqual((base["ready_phase_mask_at_close"], base["accepted_phase_mask"]), (6, 6))
        work, = base["worker_phases"]
        self.assertEqual(work["OutputReadableQpc"], 106)
        self.assertIs(work["OnlinePixelWitnessAvailable"], False)

        trace["attempts"][-1]["fields"].pop("OnlinePixelWitnessAvailable")
        trace["attempts"][-1]["fields"]["DuplicatePhaseMaskAtClose"] = "8"
        base = timing.reduce_vfg_timeline(trace)["attempts"][-1]
        self.assertIsNone(base["online_pixel_witness_available"])
        self.assertEqual(base["duplicate_phase_mask_at_close"], 8)
        self.assertEqual((base["dxgi_acceptance"], base["display_status"]), ("accepted", "unknown"))

    def test_dx11_application_present_requires_unique_thread_source_and_owner_window(self):
        trace, display = self.fixture()
        fields = dict(Frontend=94, Generation=2, Attempt=11, SourceEpoch=6, SourceSequence=2,
                      EntryQpc=103, OwnerEnterQpc=108, OwnerReturnQpc=164, ReturnQpc=166, Result=0)

        def event(pid=12, tid=34, **overrides):
            return dict(pid=pid, tid=tid, qpc=167,
                        fields={key: str(value) for key, value in (fields | overrides).items()})

        trace["application"] = [event(), event(tid=35), event(pid=13), event(SourceEpoch=8),
                                event(OwnerReturnQpc=161), event(Result=1)]
        attempts = timing.reduce_vfg_timeline(trace, display)["attempts"]
        self.assertNotIn("dx11_application_present", attempts[2])
        self.assertEqual(attempts[-1]["dx11_application_present"],
                         dict(frontend=94, generation=2, attempt=11, entry_qpc=103, owner_enter_qpc=108,
                              owner_return_qpc=164, return_qpc=166))
        trace["application"].append(event(Frontend=95))
        self.assertNotIn("dx11_application_present", timing.reduce_vfg_timeline(trace, display)["attempts"][-1])

    def test_dx12_application_present_checks_physical_swapchain(self):
        trace, display = self.fixture()
        fields = dict(Frontend="94", Generation="2", Attempt="11", SourceEpoch="6", SourceSequence="2",
                      EntryQpc="103", OwnerEnterQpc="108", OwnerReturnQpc="164", ReturnQpc="166", Result="0")
        event = dict(pid=12, tid=34, qpc=167, task="Dx12ApplicationPresent")
        trace["application"] = [dict(event, fields=dict(fields, PhysicalSwapChain="80")),
                                dict(event, fields=dict(fields, PhysicalSwapChain="81")),
                                dict(event, fields=fields)]
        attempts = timing.reduce_vfg_timeline(trace, display)["attempts"]
        self.assertNotIn("dx12_application_present", attempts[2])
        self.assertNotIn("dx11_application_present", attempts[-1])
        self.assertEqual(attempts[-1]["dx12_application_present"],
                         dict(frontend=94, generation=2, attempt=11, entry_qpc=103, owner_enter_qpc=108,
                              owner_return_qpc=164, return_qpc=166))

    def test_dx12_base_only_joins_distinct_calls_without_source_numbers(self):
        trace, display = self.fixture()
        trace["attempts"] = [self.attempt(qpc, SourceEpoch=0, SourceSequence=0) for qpc in (100, 160)]
        trace["application"] = [
            dict(pid=12, tid=34, qpc=qpc + 7, task="Dx12ApplicationPresent",
                 fields=dict(Frontend="94", Generation="2", Attempt=str(index), SourceEpoch="0", SourceSequence="0",
                             EntryQpc=str(qpc - 5), OwnerEnterQpc=str(qpc - 2), OwnerReturnQpc=str(qpc + 4),
                             ReturnQpc=str(qpc + 6), Result="0", PhysicalSwapChain="80"))
            for index, qpc in enumerate((100, 160), start=21)
        ]
        records = timing.reduce_vfg_timeline(trace, display)["attempts"]
        self.assertEqual([row["dx12_application_present"]["attempt"] for row in records], [21, 22])

    def test_async_intake_links_game_and_physical_threads_before_the_physical_call(self):
        trace, display = self.fixture()
        trace["attempts"][-1]["fields"]["SourceArrivalQpc"] = "100"
        trace["application"] = [dict(pid=12, tid=55, qpc=121, task="Dx12ApplicationPresent",
            fields=dict(PhysicalSwapChain="80", Frontend="94", Generation="2", Attempt="11",
                        SourceEpoch="6", SourceSequence="2", EntryQpc="98", OwnerEnterQpc="103",
                        OwnerReturnQpc="118", ReturnQpc="120", Result="0"))]
        intake = dict(pid=12, tid=55, qpc=117, fields=dict(PhysicalSwapChain="80", SourceEpoch="6",
                      SourceSequence="2", SourceArrivalQpc="100", IntakeQpc="116"))
        trace["intake"] = [intake]
        attempts = timing.reduce_vfg_timeline(trace, display)["attempts"]
        self.assertEqual(attempts[-1]["intake_qpc"], 116)
        self.assertEqual(attempts[-1]["dx12_application_present"]["return_qpc"], 120)
        trace["intake"].append(intake)
        self.assertNotIn("intake_qpc", timing.reduce_vfg_timeline(trace, display)["attempts"][-1])

    def test_final_color_producer_sample_does_not_replace_the_private_input_fence(self):
        trace, display = self.fixture()
        trace["attempts"][-1]["fields"].update(FinalColorProducerFence="101", FinalColorProducerValue="16",
                                              FinalColorProducerCompletedAtArrival="0", SeparateHostLayer="true")
        attempts = timing.reduce_vfg_timeline(trace, display)["attempts"]
        self.assertNotIn("final_color_producer", attempts[0])
        self.assertEqual(attempts[-1]["input_fence"], 90)
        self.assertEqual(attempts[-1]["final_color_producer"],
                         dict(fence=101, value=16, completed_at_arrival=0, separate_host_layer=True))
        trace["valid"] = False
        self.assertNotIn("final_color_producer", timing.reduce_vfg_timeline(trace, display)["attempts"][-1])

    def test_loss_holds_attribution_and_preserves_observed_results(self):
        trace, display = self.fixture()
        trace["valid"] = False
        result = timing.reduce_vfg_timeline(trace, display)
        self.assertEqual(result["dxgi_acceptance_counts"], {"unknown": 5})
        self.assertEqual(result["display_counts"], {"unknown": 5})
        self.assertEqual(result["attempts"][1]["image_ready_qpc"], 107)
        self.assertEqual(result["attempts"][0]["hresult"], 0)

    def test_same_chain_thread_and_one_to_one_assignment_required(self):
        trace, display = self.fixture()
        trace["dxgi"] += self.call(120, tid=99) + self.call(120, swapchain=91) + self.call(120, pid=99)
        result = timing.reduce_vfg_timeline(trace, display)["attempts"][2]
        self.assertEqual(result["dxgi_acceptance"], "accepted")
        self.assertEqual(result["display_status"], "unknown")
        trace["attempts"].append(self.attempt(120, phase=1, WindowGeneration=8))
        attempts = timing.reduce_vfg_timeline(trace, display)["attempts"]
        same_call = [row for row in attempts if row["present_begin_qpc"] == 119]
        self.assertEqual([row["dxgi_acceptance"] for row in same_call], ["unknown", "unknown"])

    def test_base_from_other_source_epoch_or_window_cannot_bracket_phase(self):
        for identity in (dict(WindowGeneration=8), dict(SourceEpoch=5), dict(PhysicalSwapChain=91)):
            with self.subTest(identity=identity):
                trace, display = self.fixture()
                trace["attempts"][0] = self.attempt(100, sequence=1, **identity)
                first = timing.reduce_vfg_timeline(trace, display)["attempts"][2]
                self.assertEqual(first["display_status"], "displayed")
                self.assertIsNone(first["display_phase"])

    def test_missing_and_ambiguous_external_records_do_not_become_display(self):
        trace, display = self.fixture()
        display[12, 80, 120] *= 2
        display[12, 80, 160][0]["msUntilDisplayed"] = "0"
        trace["dxgi"] += self.call(100)
        trace["dxgi"] = [row for row in trace["dxgi"] if row["qpc"] != 142]
        before, _, first, missing, after = timing.reduce_vfg_timeline(trace, display)["attempts"]
        self.assertEqual(before["dxgi_candidates"], 2)
        self.assertEqual(before["dxgi_acceptance"], "unknown")
        self.assertEqual(first["dxgi_acceptance"], "accepted")
        self.assertEqual(first["display_status"], "unknown")
        self.assertEqual(missing["dxgi_acceptance"], "unknown")
        self.assertEqual(after["display_status"], "unknown")

    def test_inconsistent_native_result_or_flags_do_not_confirm_acceptance(self):
        trace, display = self.fixture()
        trace["dxgi"][0]["flags"] = 1
        trace["dxgi"][5]["result"] = 0x087a0001
        rows = timing.reduce_vfg_timeline(trace, display)["attempts"]
        self.assertEqual(rows[0]["dxgi_acceptance"], "unknown")
        self.assertEqual(rows[2]["dxgi_acceptance"], "unknown")

    def test_rejects_an_etl_receipt_for_different_artifact(self):
        with self.assertRaisesRegex(ValueError, "PID and ETL hash"):
            timing.analyze_vfg_etl(Path(__file__), 12, None, dict(pid=12, etl_sha256="a" * 64))


class VfgAnalysisCleanupTests(unittest.TestCase):
    def setUp(self):
        tmp = timing.VFG_WORK_ROOT.parent
        tmp.mkdir(exist_ok=True)
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(dir=tmp)))
        self.capture = self.root / "capture"
        self.capture.mkdir()
        self.etl = self.capture / "original.etl"
        self.etl.write_bytes(b"original ETL")
        self.pixel = self.capture / "original.png"
        self.pixel.write_bytes(b"retained pixels")
        self.work_root = self.root / "analysis"
        self.enterContext(patch.object(timing, "VFG_WORK_ROOT", self.work_root))
        self.enterContext(patch.dict(os.environ, {"NR_NEXUS_TEST_KEEP_RAW": "0"}))

    def work_marker(self):
        marker, = self.work_root.glob("run-*/work/artifact-lifecycle.json")
        return marker

    def assert_released(self, status):
        marker = self.work_marker()
        state = timing.read_json(marker)
        self.assertEqual(state["status"], status)
        self.assertEqual(state["disposables"], [])
        self.assertFalse((marker.parent / "trace.xml").exists())
        self.assertFalse((marker.parent / "display.csv").exists())
        self.assertFalse((marker.parent / "scratch").exists())
        self.assertEqual(self.etl.read_bytes(), b"original ETL")
        self.assertEqual(self.pixel.read_bytes(), b"retained pixels")
        return {entry["path"] for entry in state["cleanup"]}

    def test_filtered_export_and_display_release_only_registered_files(self):
        reader = self.root / "read-vfg-etl.exe"
        reader.write_bytes(b"same filter build")
        seen = []

        def export(command, output, stderr, **kwargs):
            state = timing.read_json(self.work_marker())
            self.assertEqual(state["status"], "Running")
            self.assertEqual({entry["path"]: entry["kind"] for entry in state["disposables"]},
                             {"trace.xml": "raw-readback", "display.csv": "raw-readback", "scratch": "private-scratch"})
            seen.append(command)
            stderr.write_text("exported", encoding="utf-8")
            output.write_text("exported", encoding="utf-8")
            (kwargs["scratch"] / (output.name + ".tmp")).write_bytes(b"generated sidecar")
            (output.parent / "unregistered.txt").write_bytes(b"keep unrelated file")
            return 0

        capture_receipt = dict(pid=12, qpc_frequency=1000, etl_sha256=hashlib.sha256(self.etl.read_bytes()).hexdigest())
        trace = dict(valid=True, dxgi=[], attempts=[], qpc_frequency=1000)
        reapers = []
        launch = subprocess.Popen

        def observe_reaper(argv, **options):
            self.assertIn("--vfg-work-reaper", argv)
            process = launch(argv, **options)
            reapers.append(process)
            return process

        with (patch.object(timing.subprocess, "Popen", side_effect=observe_reaper),
              patch.object(timing, "run_vfg_export", side_effect=export),
              patch.object(timing, "read_vfg_trace", return_value=trace),
              patch.object(timing, "read_vfg_display", return_value={})):
            result = timing.analyze_vfg_etl(self.etl, 12, Path("presentmon.exe"), capture_receipt, etl_reader=reader)
        self.assertEqual([process.poll() for process in reapers], [0] if os.name == "nt" else [])
        self.assertEqual(seen[0][:3], [str(reader.resolve()), str(self.etl), "12"])
        self.assertEqual(seen[1][0], "presentmon.exe")
        self.assertEqual(result["trace"]["exporter"]["kind"], "filtered_etw")
        self.assertEqual(Path(result["analysis_work_receipt"]), self.work_marker())
        self.assertEqual(self.assert_released("Passed"),
                         {"trace.xml", "display.csv", "scratch/trace.xml.tmp", "scratch/display.csv.tmp"})
        self.assertTrue((self.work_marker().parent / "etl-export.log").exists())
        self.assertEqual((self.work_marker().parent / "unregistered.txt").read_bytes(), b"keep unrelated file")

    def test_parse_error_releases_partial_export(self):
        def export(command, output, stderr, **kwargs):
            self.assertEqual(command[0], "tracerpt.exe")
            self.assertEqual(kwargs["size_limit"], timing.TRACERPT_XML_LIMIT)
            output.write_text("<partial>", encoding="utf-8")
            (kwargs["scratch"] / "RPT7A65.tmp").touch()
            return 0

        with patch.object(timing, "run_vfg_export", side_effect=export), self.assertRaises(ParseError):
            timing.analyze_vfg_etl(self.etl, 12, None)
        self.assertEqual(self.assert_released("Failed"), {"trace.xml", "scratch/RPT7A65.tmp"})

    def test_cancellation_releases_partial_export(self):
        def export(command, output, stderr, **kwargs):
            output.write_bytes(b"partial")
            (kwargs["scratch"] / "RPT7A66.tmp").touch()
            raise KeyboardInterrupt

        with patch.object(timing, "run_vfg_export", side_effect=export), self.assertRaises(KeyboardInterrupt):
            timing.analyze_vfg_etl(self.etl, 12, None)
        self.assertEqual(self.assert_released("Failed"), {"trace.xml", "scratch/RPT7A66.tmp"})

    def test_private_scratch_preserves_unknown_directory_and_reports_it(self):
        def export(command, output, stderr, **kwargs):
            scratch = kwargs["scratch"]
            (scratch / "sidecar.tmp").touch()
            unknown = scratch / "unknown-directory"
            unknown.mkdir()
            (unknown / "retained.dat").write_bytes(b"unknown data")
            return 1

        with patch.object(timing, "run_vfg_export", side_effect=export), self.assertRaises(subprocess.CalledProcessError):
            timing.analyze_vfg_etl(self.etl, 12, None)
        marker = self.work_marker()
        state = timing.read_json(marker)
        self.assertEqual(state["status"], "Failed")
        self.assertEqual([item["path"] for item in state["disposables"]], ["scratch"])
        self.assertEqual([item["path"] for item in state["cleanup"]], ["scratch/sidecar.tmp"])
        self.assertEqual([item["path"] for item in state["cleanupErrors"]], ["scratch/unknown-directory"])
        self.assertEqual((marker.parent / "scratch/unknown-directory/retained.dat").read_bytes(), b"unknown data")

    def test_private_scratch_preserves_reparse_entry_and_its_in_tree_target(self):
        lifecycle = timing.output_lifecycle
        work = self.root / "work"
        lifecycle.initialize(work)
        scratch = lifecycle.register_private_scratch(work, "scratch")
        entry = scratch / "unknown.tmp"
        entry.touch()
        target = work / "original.txt"
        target.write_bytes(b"keep target")
        resolve, lstat = Path.resolve, Path.lstat

        def resolve_entry(path, *args, **kwargs):
            return target if path == entry else resolve(path, *args, **kwargs)

        def lstat_entry(path, *args, **kwargs):
            if path == entry:
                return SimpleNamespace(st_mode=stat.S_IFREG, st_file_attributes=stat.FILE_ATTRIBUTE_REPARSE_POINT)
            return lstat(path, *args, **kwargs)

        # Model an unclassified Windows file reparse point without needing
        # SeCreateSymbolicLinkPrivilege on the test host.
        with patch.object(Path, "resolve", resolve_entry), patch.object(Path, "lstat", lstat_entry):
            lifecycle.finish(work, "Passed")
        state = timing.read_json(work / "artifact-lifecycle.json")
        self.assertEqual(target.read_bytes(), b"keep target")
        self.assertTrue(entry.exists())
        self.assertEqual(state["cleanup"], [])
        self.assertEqual([item["path"] for item in state["cleanupErrors"]], ["scratch/unknown.tmp"])

    def test_oversized_file_stops_owned_exporter(self):
        xml = self.root / "trace.xml"
        scratch = self.root / "scratch"
        scratch.mkdir()
        code = "from pathlib import Path; import sys, time; Path(sys.argv[1]).write_bytes(b'x' * 256); time.sleep(20)"
        with self.assertRaisesRegex(OSError, "exceeded its 64-byte limit"):
            timing.run_vfg_export([sys.executable, "-B", "-c", code, str(xml)], xml, self.root / "export.log",
                                  scratch=scratch, size_limit=64)
        self.assertEqual(xml.stat().st_size, 256)

    def waiting_exporter(self):
        script = self.root / "waiting_exporter.py"
        script.write_text("import os, sys, time\nfrom pathlib import Path\n"
                          "(Path.cwd() / 'RPT7A65.tmp').touch()\n"
                          "(Path(os.environ['TEMP']) / 'RPT7A66.tmp').touch()\n"
                          "Path(sys.argv[2]).write_text(str(os.getpid()))\ntime.sleep(20)\n", encoding="utf-8")
        return script

    @unittest.skipUnless(os.name == "nt", "Windows exporter lifetime")
    def test_interrupt_stops_live_exporter_and_releases_without_maintenance(self):
        script = self.waiting_exporter()
        done = Event()
        exporters = []

        def interrupt_when_exporting():
            while not done.wait(0.02):
                for xml in self.work_root.glob("run-*/work/trace.xml"):
                    contents = xml.read_text()
                    if contents:
                        exporters.append(int(contents))
                        interrupt_main()
                        return

        interrupter = Thread(target=interrupt_when_exporting, daemon=True)
        interrupter.start()
        try:
            with self.assertRaises(KeyboardInterrupt):
                timing.analyze_vfg_etl(script, 12, None, etl_reader=Path(sys.executable))
        finally:
            done.set()
            interrupter.join(timeout=5)
        exporter_pid, = exporters
        self.assertFalse(timing.output_lifecycle._owner_active(exporter_pid))
        self.assertEqual(self.assert_released("Failed"),
                         {"trace.xml", "scratch/RPT7A65.tmp", "scratch/RPT7A66.tmp"})

    @unittest.skipUnless(os.name == "nt", "Windows exporter lifetime")
    def test_force_killed_analysis_is_reaped_without_manual_maintenance(self):
        script = self.waiting_exporter()
        lifecycle = timing.output_lifecycle
        code = ("from pathlib import Path; import sys; import fg_timing; "
                "fg_timing.VFG_WORK_ROOT = Path(sys.argv[2]); "
                "fg_timing.analyze_vfg_etl(Path(sys.argv[1]), 12, None, etl_reader=Path(sys.executable))")
        with subprocess.Popen([sys.executable, "-B", "-c", code, str(script), str(self.work_root)],
                              cwd=Path(timing.__file__).parent, stderr=subprocess.DEVNULL) as owner:
            try:
                deadline = time.monotonic() + 5
                while not (xml := next(self.work_root.glob("run-*/work/trace.xml"), None)) or not xml.stat().st_size:
                    self.assertIsNone(owner.poll())
                    self.assertLess(time.monotonic(), deadline)
                    time.sleep(0.01)
                exporter_pid = int(xml.read_text())
                marker = xml.parent / "artifact-lifecycle.json"
                self.assertEqual(timing.read_json(marker)["status"], "Running")
                self.assertTrue(xml.exists())
                self.assertTrue((xml.parent / "scratch/RPT7A65.tmp").exists())
                self.assertTrue((xml.parent / "scratch/RPT7A66.tmp").exists())
                neighbor = xml.parent / "unrelated"
                lifecycle.initialize(neighbor)
                lifecycle.register_disposable(neighbor, [Path("sidecar.tmp")])
                (neighbor / "sidecar.tmp").write_bytes(b"separate abandoned work")
                neighbor_state = timing.read_json(neighbor / "artifact-lifecycle.json")
                lifecycle._write(neighbor, dict(neighbor_state, ownerPid=0))
            finally:
                owner.kill()
                owner.wait(timeout=5)
        deadline = time.monotonic() + 5
        while timing.output_lifecycle._owner_active(exporter_pid):
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.01)
        while True:
            try:
                state = timing.read_json(marker)
                if state["status"] == "Failed":
                    break
            except json.JSONDecodeError:
                pass
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.01)
        self.assertFalse(xml.exists())
        self.assertFalse((xml.parent / "scratch").exists())
        self.assertEqual(state["failureReason"], "owner process no longer exists")
        self.assertEqual(state["disposables"], [])
        self.assertEqual({item["path"] for item in state["cleanup"]},
                         {"trace.xml", "scratch/RPT7A65.tmp", "scratch/RPT7A66.tmp"})
        self.assertEqual((neighbor / "sidecar.tmp").read_bytes(), b"separate abandoned work")
        self.assertEqual(timing.read_json(neighbor / "artifact-lifecycle.json")["status"], "Running")
        self.assertEqual(self.etl.read_bytes(), b"original ETL")
        self.assertEqual(self.pixel.read_bytes(), b"retained pixels")


if __name__ == "__main__":
    unittest.main()
