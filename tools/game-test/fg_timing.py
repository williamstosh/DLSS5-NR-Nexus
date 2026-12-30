"""Relate FG observations to native GPU execution and VFG physical presents."""
import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
from contextlib import ExitStack, contextmanager
import csv
from decimal import Decimal, InvalidOperation
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
from statistics import mean, median
import subprocess
import sys
from tempfile import mkdtemp
from xml.etree import ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "offline"))
import output_lifecycle
from suites import _WindowsProcessJob

VFG_WORK_ROOT = Path(__file__).resolve().parents[2] / "tmp" / "vfg-analysis"
TRACERPT_XML_LIMIT = 512 * 1024 * 1024


def read_json(path):
    return json.loads(Path(path).read_text(encoding="utf-8-sig"))


def describe(values):
    values = sorted(values)
    if not values:
        return {"n": 0}
    return dict(n=len(values), mean=mean(values), median=median(values),
                p95=values[math.ceil(len(values) * .95) - 1],
                p99=values[math.ceil(len(values) * .99) - 1], maximum=values[-1])


def source_metrics(document):
    phases = defaultdict(list)
    for frame in document["frames"]:
        phases[frame["phase"]].append(frame)
    result = {}
    for name, rows in phases.items():
        sources = {(frame["source_handle"], frame["source_generation"]) for frame in rows}
        if len(sources) != 1:
            raise ValueError("A phase must contain one successful-SR source and generation")
        rows.sort(key=lambda f: (f["source_handle"], f["source_generation"], f["source_sequence"]))
        intervals = []
        pairs = []
        counts = defaultdict(int)
        costs = defaultdict(list)
        for frame in rows:
            counts[str(frame["delivery"])] += 1
            timing = frame.get("nr_gpu")
            if timing and timing.get("valid") and timing.get("samples") == 1 and frame["source_gpu"] == "complete":
                costs[frame["delivery"]].append(timing["total_us"] / 1000)
        for first, second in zip(rows, rows[1:]):
            if (first["source_handle"], first["source_generation"], first["source_sequence"] + 1) != (
                    second["source_handle"], second["source_generation"], second["source_sequence"]):
                continue
            if first["sr_result"] != 1 or second["sr_result"] != 1:
                continue
            elapsed = (second["sr_success_ns"] - first["sr_success_ns"]) / 1e6
            if elapsed <= 0:
                raise ValueError("Non-increasing successful SR clock")
            intervals.append(elapsed)
            if first["delivery"] == "refresh" and second["delivery"] == "reuse":
                timings = [row.get("nr_gpu") for row in (first, second)]
                if (all(row["source_gpu"] == "complete" for row in (first, second))
                        and all(t and t.get("valid") and t.get("samples") == 1 for t in timings)):
                    pairs.append(sum(t["total_us"] for t in timings) / 1000)
        result[name] = dict(frames=len(rows), deliveries=dict(counts),
                            successful_sr_interval_ms=describe(intervals),
                            successful_sr_fps=(1000 / mean(intervals) if intervals else None),
                            nr_gpu_ms_by_delivery={kind: describe(values) for kind, values in costs.items()},
                            refresh_reuse_pair_gpu_ms=describe(pairs))
    return result


def read_trace(path):
    header = None
    terminal = None
    rows = []
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for line_number, raw in enumerate(stream, 1):
            digest.update(raw)
            row = json.loads(raw)
            row["line"] = line_number
            if row["type"] == "header":
                if header is not None:
                    raise ValueError("Multiple ETW headers")
                header = row
            elif row["type"] == "end":
                if terminal is not None:
                    raise ValueError("Multiple ETW terminal records")
                terminal = row
            elif row["type"] == "event":
                if (row["provider"] in ("d3d12", "dxgi")
                        or row["provider"] == "dxgkrnl" and row["id"] in (178, 180)):
                    rows.append(row)
    if not header or not terminal or header.get("qpc_frequency", 0) <= 0:
        raise ValueError("Missing ETW identity, frequency or terminal record")
    losses = {name: terminal.get(name) for name in (
        "events_lost", "realtime_buffers_lost", "log_buffers_lost", "consumer_events_lost")}
    valid = all(value == 0 for value in losses.values())
    valid &= all(terminal.get(name) == 0 for name in ("stop_win32", "process_win32"))
    rows.sort(key=lambda row: (row["qpc"], row["line"]))
    return dict(header=header, terminal=terminal, rows=rows, valid=valid,
                losses=losses, sha256=digest.hexdigest())


def execute_batches(trace):
    stacks = defaultdict(list)
    completed = []
    for row in trace["rows"]:
        if row["provider"] != "d3d12" or row["id"] not in (53, 54, 139, 140):
            continue
        lists = tuple(row.get("lists", [row.get("list")]))
        if not lists or any(value is None for value in lists):
            continue
        key = row["pid"], row["tid"], row["queue"], lists, (53 if row["id"] in (53, 54) else 139)
        if row["id"] in (53, 139):
            stacks[key].append(row)
        elif stacks[key]:
            entry = stacks[key].pop()
            if row["qpc"] <= entry["qpc"]:
                raise ValueError("Invalid native Execute interval")
            completed.append(dict(entry=entry, returned=row))
    return completed


def packet_retirements(trace, batch):
    start, end = batch["entry"], batch["returned"]
    submissions = [row for row in trace["rows"]
                   if row["provider"] == "dxgkrnl" and row["id"] == 178 and row.get("packet_type") == 0
                   and row["pid"] == start["pid"] and row["tid"] == start["tid"]
                   and start["qpc"] <= row["qpc"] <= end["qpc"]]
    packets = []
    for submit in submissions:
        matches = [row for row in trace["rows"] if row["provider"] == "dxgkrnl" and row["id"] == 180
                   and (row.get("context"), row.get("sequence"), row.get("packet_type")) == (
                       submit["context"], submit["sequence"], 0) and row["qpc"] >= submit["qpc"]]
        packets.append(dict(submit_line=submit["line"], context=submit["context"], sequence=submit["sequence"],
                            retire_line=(matches[0]["line"] if len(matches) == 1 else None),
                            retire_qpc=(matches[0]["qpc"] if len(matches) == 1 else None),
                            retire_matches=len(matches)))
    complete = bool(packets) and all(packet["retire_qpc"] is not None for packet in packets)
    return dict(packets=packets, batch_retired_qpc=(max(p["retire_qpc"] for p in packets) if complete else None))


def relate_submission(trace, batches, fact):
    frequency = trace["header"]["qpc_frequency"]
    # Steady-clock nanoseconds on MSVC and these ETW records share QPC. Keep
    # integer cross-products rather than rounding a boundary by a clock tick.
    candidates = [batch for batch in batches
                  if batch["entry"]["tid"] == fact["thread_id"]
                  and batch["entry"]["queue"] == fact["queue"]
                  and fact["list"] in batch["entry"].get("lists", [batch["entry"].get("list")])
                  and fact["execute_entry_ns"] * frequency <= batch["entry"]["qpc"] * 1_000_000_000
                  and batch["returned"]["qpc"] * 1_000_000_000 <= fact["execute_return_ns"] * frequency]
    result = dict(first_submission=fact["first_submission"], reservation_index=fact["submission_index"],
                  signal_succeeded=fact["signal_succeeded"], execute_matches=len(candidates),
                  native_list=fact["list"], queue=fact["queue"])
    if not trace["valid"]:
        return dict(result, status="trace_loss_or_incomplete")
    if len(candidates) != 1:
        return dict(result, status="native_execute_not_unique")
    batch = candidates[0]
    result.update(execute_entry_line=batch["entry"]["line"], execute_return_line=batch["returned"]["line"])
    result["retirement_scope"] = "whole native Execute batch"
    result.update(packet_retirements(trace, batch))
    result["status"] = ("batch_retired" if result["batch_retired_qpc"] is not None else "batch_retirement_unproven")
    return result


def observation_metrics(trace, batches, observed):
    result = dict(request_generation=observed["request_generation"], state=observed["state"],
                  reason=observed["reason"], source_frames=observed["source_frames"],
                  overflow=observed["overflow"], submissions=[], frame_times_ms=[], sources=[])
    source_events = [event for event in observed["events"] if event["kind"] == "source_success"]
    for event in observed["events"]:
        if event["kind"] == "sr_queue_submission":
            fact = dict(event["submission"], thread_id=event["thread_id"])
            matched = relate_submission(trace, batches, fact)
            matched.update(list_id=fact["list_id"], generation=fact["generation"],
                           observation_sequence=event["sequence"])
            result["submissions"].append(matched)
        elif event["kind"] == "xefg_constants":
            constants = event["constants"]
            result["frame_times_ms"].append(dict(sdk_context=constants["sdk_context"], epoch=constants["epoch"],
                present_id=constants["present_id"], api_result=event["api_result"], requested_value=constants["frame_time_ms"]))
    for event in observed["events"]:
        if event["kind"] != "sr_copyback_recorded":
            continue
        source = event["source"]
        recording = source["recording"]
        matches = [row for row in result["submissions"]
                   if (row["list_id"], row["generation"]) == (recording["list_id"], recording["generation"])]
        cycle_start = next((row for row in source_events if row["source"] == {
            "handle": source["handle"], "generation": source["generation"], "sequence": source["sequence"]}), None)
        cycle_end = next((row["observed_ns"] for row in source_events
                          if row["observed_ns"] > event["observed_ns"]), None)
        presents = [row for row in observed["events"] if row["kind"] == "xefg_present_entry"
                    and row["thread_id"] == event["thread_id"] and cycle_start is not None
                    and cycle_end is not None and cycle_start["observed_ns"] <= row["observed_ns"] < cycle_end]
        first = [row for row in matches if row["first_submission"]]
        row = dict(source=source, matched_submissions=len(matches), first_submission_matches=len(first),
                   same_thread_proxy_calls_in_source_cycle=len(presents))
        if len(first) == 1 and len(presents) == 1 and first[0].get("batch_retired_qpc") is not None:
            present = presents[0]
            retired_ns = first[0]["batch_retired_qpc"] * 1_000_000_000 / trace["header"]["qpc_frequency"]
            row.update(proxy_call_id=present["call_id"], present_id=present["present"]["present_id"],
                       batch_retired_ms_before_proxy_entry=(present["observed_ns"] - retired_ns) / 1e6,
                       association="same-thread CPU source cycle; not a source-to-FG pixel proof")
            returns = [item for item in observed["events"] if item["kind"] == "xefg_present_return"
                       and item["call_id"] == present["call_id"]]
            if len(returns) == 1:
                row["batch_retired_ms_before_proxy_return"] = (returns[0]["api_return_ns"] - retired_ns) / 1e6
        result["sources"].append(row)
    return result


def service_metrics(document, phases):
    result = {}
    for phase in phases:
        if not phase["name"].startswith("present_"):
            continue
        first_ns, last_ns = phase["start"]["ns"], phase["end"]["ns"]
        rows = [row for row in document["events"]
                if first_ns <= row.get("xefg", {}).get("service_entry_ns", 0) < last_ns]
        rows.sort(key=lambda row: row["xefg"]["application_frame"])
        valid = [row for row in rows if row["status"] == "valid" and row["samples"] == 1
                 and row["gpu_state"] == "GPU complete: single submission" and row["xefg"]["output_ready"]]
        intervals = []
        pairs = []
        available = {id(row) for row in valid}
        index = 0
        while index + 1 < len(rows):
            a, b = rows[index:index + 2]
            x, y = a["xefg"], b["xefg"]
            adjacent = x["stream_epoch"] == y["stream_epoch"] and x["application_frame"] + 1 == y["application_frame"]
            if adjacent:
                intervals.append((y["service_entry_ns"] - x["service_entry_ns"]) / 1e6)
            reuse_phase = phase["name"].endswith("_x2")
            paired = x["refresh"] and (y["reuse"] if reuse_phase else y["refresh"])
            if adjacent and paired and id(a) in available and id(b) in available:
                pairs.append({key: (a["timing_us"][key] + b["timing_us"][key]) / 1000
                              for key in ("service_total", "eval", "staging", "writeback")})
                # Cadence uses every adjacent pair, while cost pairs do not overlap.
                if index + 2 < len(rows):
                    c = rows[index + 2]["xefg"]
                    if y["stream_epoch"] == c["stream_epoch"] and y["application_frame"] + 1 == c["application_frame"]:
                        intervals.append((c["service_entry_ns"] - y["service_entry_ns"]) / 1e6)
                index += 2
            else:
                index += 1
        result[phase["name"]] = dict(recorded_rows=len(rows), completed_ready_rows=len(valid),
            refreshes=sum(row["xefg"]["refresh"] for row in valid), reuses=sum(row["xefg"]["reuse"] for row in valid),
            model_evaluates=sum(row["xefg"]["model_evaluates"] for row in valid),
            application_service_interval_ms=describe(intervals),
            application_service_fps=(1000 / mean(intervals) if intervals else None),
            nonoverlapping_pair_gpu_ms={key: describe([pair[key] for pair in pairs])
                                       for key in ("service_total", "eval", "staging", "writeback")})
    return result


def sdk_metrics(phase):
    # The first emitted interval may begin before the phase. Later intervals
    # are bounded by the first and last emissions captured within this phase.
    rows = []
    context = None
    for line in phase["sdk_intervals"]:
        fields = dict(re.findall(r"(context|seconds|application_presents|status_samples|displayed_frames|sdk_fg_enabled)=([0-9a-fA-F.]+)", line))
        if not all(key in fields for key in ("context", "seconds", "application_presents", "displayed_frames", "sdk_fg_enabled")):
            raise ValueError("Incomplete XeFG interval")
        if context is not None and context != fields["context"]:
            return dict(status="multiple_contexts")
        context = fields["context"]
        rows.append(fields)
    complete = rows[1:]
    duration = sum(float(row["seconds"]) for row in complete)
    applications = sum(int(row["application_presents"]) for row in complete)
    outputs = sum(int(row["displayed_frames"]) for row in complete)
    samples_known = bool(complete) and all("status_samples" in row for row in complete)
    samples = (sum(int(row["status_samples"]) for row in complete) if samples_known else None)
    covered = samples_known and all(int(row["status_samples"]) == int(row["application_presents"]) for row in complete)
    return dict(complete_intervals=len(complete), seconds=duration, application_presents=applications,
                sampled_sdk_outputs=outputs, status_samples=samples, status_covers_all_applications=covered,
                application_fps=(applications / duration if duration else None),
                sdk_queued_fps=(outputs / duration if duration and covered else None),
                sampled_sdk_outputs_per_second=(outputs / duration if duration else None),
                sdk_outputs_per_application=(outputs / applications if applications and covered else None),
                sdk_outputs_per_status_sample=(outputs / samples if samples else None),
                interval_end_enabled=[int(row["sdk_fg_enabled"]) for row in complete],
                enabled_scope="last queried status at each interval end; interior state unobserved")


def display_metrics(path, phase, frequency, pid):
    window_start = phase["start"]["ns"] * frequency
    window_end = phase["end"]["ns"] * frequency

    def in_window(qpc):
        return window_start <= qpc * 1_000_000_000 < window_end

    groups = defaultdict(list)
    with Path(path).open(encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            if int(row["ProcessID"]) != pid:
                continue
            qpc = int(row["QPCTime"])
            if in_window(qpc):
                groups[row["SwapChainAddress"]].append((qpc, row))
    result = {}
    for swapchain, rows in groups.items():
        # A queued frame from one layout may reach the display after the next
        # starts. Keep only events whose present and display share the window.
        displayed = set()
        outside_phase = 0
        for qpc, row in rows:
            if row["Dropped"] != "0":
                continue
            until_display_ms = float(row["msUntilDisplayed"])
            if not until_display_ms > 0:
                continue
            display_qpc = qpc + round(until_display_ms * frequency / 1000)
            if in_window(display_qpc):
                displayed.add(display_qpc)
            else:
                outside_phase += 1
        displayed = sorted(displayed)
        intervals = [(b - a) * 1000 / frequency for a, b in zip(displayed, displayed[1:])]
        result[swapchain] = dict(present_events=len(rows), displayed_event_timestamps=len(displayed),
            displayed_events_outside_phase=outside_phase,
            present_api_ms=describe([float(row["msInPresentAPI"]) for _, row in rows]),
            displayed_event_interval_ms=describe(intervals),
            displayed_event_fps=(1000 / mean(intervals) if intervals else None),
            modes=sorted({row["PresentMode"] for _, row in rows}), generated_frame_identity="unknown")
    return result


VFG_PROVIDER = "{c00e8f13-a380-4f1c-b763-765f852b4e1f}"
DXGI_PROVIDER = "{ca11c036-0102-4a2d-a6ad-f03cfed5d3c9}"
ETW_TRACE_PROVIDER = "{9e814aad-3204-11d2-9a82-006008a86939}"
DXGI_START = {42, 55}
DXGI_STOP = {43: 42, 56: 55}
VFG_SOURCE_FIELDS = ("PhysicalSwapChain", "WindowGeneration", "SourceEpoch", "SourceSequence")
VFG_CLOSE_REASONS = {1: "base_presented", 2: "base_failed", 3: "phases_resolved",
                     4: "deadline", 5: "no_slot", 6: "output_failed"}


def etw_int(value):
    if isinstance(value, str):
        value = value.strip()
        if value:
            return int(value, 16 if value.lower().startswith("0x") else 10)
    return None


SCENE_TASKS = frozenset(("SceneConsumer", "AmdFlowDx11NrUse", "StandaloneXeFGNrEvaluate",
                         "StandaloneXeFGNrCopy11", "StandaloneXeFGGuideSource", "StandaloneXeFGGuideAccepted",
                         "StandaloneFsrGenerate", "SceneLayerDx11Take", "SceneLayerDx12Take", "SceneLayerStagedProbe",
                         "SceneLayerCounts", "SceneLayerInputPixels", "SceneCameraOwners11", "SceneMotionReading",
                         "StandaloneXeFGIngressPrepare",
                         "StandaloneXeFGGuidePixels", "StandaloneXeFGLayerPixels", "SceneSparseTransfer",
                         "SceneSparsePixels", "SceneSparseSrEvaluate"))


def read_vfg_trace(path, pid, *, include_scene=False):
    """Read the VFG and canonical DXGI analytic events from tracerpt -rts XML."""
    events = ET.iterparse(path, events=("start", "end"))
    _, root = next(events)
    tag = "{http://schemas.microsoft.com/win/2004/08/events/event}"
    headers, attempts, work, pacing, application, intake, dxgi = [], [], [], [], [], [], []
    ordinary = []
    scene_events = []
    sdk_runs = []
    for action, element in events:
        if action != "end" or element.tag != tag + "Event":
            continue
        system = element.find(tag + "System")
        provider = system.find(tag + "Provider").get("Guid", "").lower()
        event_id = etw_int(system.findtext(tag + "EventID"))
        identity = system.find(tag + "Execution")
        event_pid = etw_int(identity.get("ProcessID"))
        task = element.findtext(f"{tag}RenderingInfo/{tag}Task")
        header = provider == ETW_TRACE_PROVIDER and system.findtext(tag + "Opcode") == "0"
        vfg = provider == VFG_PROVIDER and task == "StandaloneVfgDx12Present"
        worker = provider == VFG_PROVIDER and task == "StandaloneVfgDx12Work"
        sdk_run = provider == VFG_PROVIDER and task == "StandaloneVfgSdkRun"
        release = provider == VFG_PROVIDER and task == "StandaloneVfgPresentFenceSignal"
        application_present = provider == VFG_PROVIDER and task in ("Dx11ApplicationPresent", "Dx12ApplicationPresent")
        ordinary_present = include_scene and provider == VFG_PROVIDER and task == "Dx11OrdinaryApplicationPresent"
        intake_event = provider == VFG_PROVIDER and task == "StandaloneVfgIntake"
        native = provider == DXGI_PROVIDER and (event_id in DXGI_START or event_id in DXGI_STOP)
        scene = include_scene and provider == VFG_PROVIDER and task in SCENE_TASKS
        if header or event_pid == pid and (vfg or worker or sdk_run or release or application_present or ordinary_present
                                           or intake_event or native or scene):
            fields = {item.get("Name"): item.text for item in element.findall(f"{tag}EventData/{tag}Data")}
            qpc = etw_int(system.find(tag + "TimeCreated").get("RawTime"))
            if qpc is None:
                raise ValueError("Expected raw QPC timestamps from tracerpt -rts")
            row = dict(pid=event_pid, tid=etw_int(identity.get("ThreadID")), qpc=qpc, id=event_id)
            if header:
                headers.append(fields)
            elif vfg:
                attempts.append(dict(row, fields=fields))
            elif worker:
                work.append(dict(row, fields=fields))
            elif sdk_run:
                sdk_runs.append(dict(row, fields=fields))
            elif release:
                pacing.append(dict(row, fields=fields))
            elif application_present:
                application.append(dict(row, task=task, fields=fields))
            elif ordinary_present:
                ordinary.append(dict(row, task=task, fields=fields))
            elif intake_event:
                intake.append(dict(row, fields=fields))
            elif scene:
                scene_events.append(dict(row, task=task, fields=fields))
            else:
                dxgi.append(dict(row, swapchain=etw_int(fields.get("pIDXGISwapChain")),
                                 flags=etw_int(fields.get("Flags")), sync_interval=etw_int(fields.get("SyncInterval")),
                                 result=etw_int(fields.get("Result"))))
        root.remove(element)
    if len(headers) != 1:
        raise ValueError("Expected the header of one ETL session")
    header = headers[0]
    frequency = etw_int(header.get("PerfFreq"))
    if not frequency or etw_int(header.get("ReservedFlags")) != 1:
        raise ValueError("Expected a QPC-clocked ETL session")
    losses = {name: etw_int(header.get(name)) for name in ("EventsLost", "BuffersLost")}
    start_time, end_time = (etw_int(header.get(name)) for name in ("StartTime", "EndTime"))
    valid = all(value == 0 for value in losses.values()) and bool(start_time and end_time and start_time < end_time)
    if ordinary and valid:
        application.extend(ordinary_dx11_presents(ordinary, dxgi, application))
        application.sort(key=lambda row: row["qpc"])
    return dict(pid=pid, qpc_frequency=frequency, losses=losses, valid=valid,
                session=header.get("SessionNameString"), start_filetime=start_time,
                end_filetime=end_time, attempts=attempts, work=work, pacing=pacing,
                application=application, intake=intake, dxgi=dxgi, sdk_runs=sdk_runs, scene_events=scene_events)


def index_dxgi_presents(rows):
    stacks = defaultdict(list)
    calls = defaultdict(list)
    for row in sorted(rows, key=lambda value: value["qpc"]):
        event_id = row["id"]
        stack = stacks[row["pid"], row["tid"], DXGI_STOP.get(event_id, event_id)]
        if event_id in DXGI_START:
            call = dict(begin=row, end=None)
            stack.append(call)
            calls[row["pid"], row["tid"], row["swapchain"]].append(call)
        elif stack:
            stack.pop()["end"] = row
    return {key: ([call["begin"]["qpc"] for call in found], found) for key, found in calls.items()}


def ordinary_dx11_presents(events, dxgi, frontends):
    """Pair a confirmed ordinary application turn with its one accepted native Present."""
    indexed = index_dxgi_presents(dxgi)
    wrapped = defaultdict(list)
    for row in sorted(frontends, key=lambda row: row["qpc"]):
        wrapped[row["pid"], row["tid"]].append(row["qpc"])
    matched = {}
    for row in events:
        fields = row["fields"]
        thread = row["pid"], row["tid"]
        chain, entry, returned = (etw_int(fields.get(k)) for k in ("Frontend", "EntryQpc", "ReturnQpc"))
        if not all(etw_int(fields.get(k)) for k in ("Window", "Generation", "SourceEpoch", "SourceSequence")):
            continue
        if not (all(thread) and chain and entry and returned and entry <= returned <= row["qpc"]):
            continue
        # A frontend reports its own source inside the ReShade callback interval.
        owners = wrapped[thread]
        if bisect_left(owners, entry) != bisect_right(owners, returned):
            continue
        key = (*thread, chain)
        stamps, calls = indexed.get(key, ((), ()))
        first = bisect_left(stamps, entry)
        if bisect_right(stamps, returned) != first + 1:
            continue
        begin, end = calls[first]["begin"], calls[first]["end"]
        if (begin["flags"] is None or begin["flags"] & 1 or not end or end["result"] != 0
                or not begin["qpc"] <= end["qpc"] <= returned):
            continue
        # Duplicate callback records cannot claim the same native call twice.
        identity = key, first
        matched[identity] = None if identity in matched else dict(row, fields=dict(
            fields, Result=str(end["result"]), OwnerEnterQpc=str(begin["qpc"]), OwnerReturnQpc=str(end["qpc"])))
    return [row for row in matched.values() if row is not None]


def read_vfg_display(path, pid):
    rows = defaultdict(list)
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        if not {"ProcessID", "SwapChainAddress", "QPCTime", "Runtime", "Dropped", "msUntilDisplayed"} <= set(reader.fieldnames or ()):
            raise ValueError("Expected PresentMon v1 display metrics with raw QPC")
        for row in reader:
            if etw_int(row["ProcessID"]) == pid and row["Runtime"] == "DXGI":
                rows[pid, etw_int(row["SwapChainAddress"]), etw_int(row["QPCTime"])].append(row)
    return rows


def index_application_presents(events, include_bridge_b_only=False):
    calls = defaultdict(list)
    for row in events:
        fields = row["fields"]
        if etw_int(fields.get("Result")) != 0:
            continue
        epoch, sequence, frontend, generation, attempt = (
            etw_int(fields.get(name)) for name in ("SourceEpoch", "SourceSequence", "Frontend", "Generation", "Attempt"))
        entry, owner_enter, owner_return, returned = (
            etw_int(fields.get(name)) for name in ("EntryQpc", "OwnerEnterQpc", "OwnerReturnQpc", "ReturnQpc"))
        identity = row["pid"], row["tid"], epoch, sequence
        dx12 = row.get("task") == "Dx12ApplicationPresent"
        physical = etw_int(fields.get("PhysicalSwapChain"))
        # B-only may bypass temporal source assignment. In this case the DX12
        # owner interval and physical chain still identify the accepted flip.
        valid_source = bool(epoch and sequence) or ((dx12 or include_bridge_b_only) and (epoch, sequence) == (0, 0))
        if (all(identity[:2]) and valid_source and (not dx12 or physical)
                and all((frontend, generation, attempt, entry, owner_enter, owner_return, returned))
                and entry <= owner_enter <= owner_return <= returned <= row["qpc"]):
            name = "dx12_application_present" if dx12 else "dx11_application_present"
            payload = dict(frontend=frontend, generation=generation, attempt=attempt,
                           entry_qpc=entry, owner_enter_qpc=owner_enter,
                           owner_return_qpc=owner_return, return_qpc=returned)
            calls[identity].append((name, physical, payload))
    return calls


def reduce_vfg_sdk_runs(trace, attempts):
    if not trace["valid"]:
        return []
    bases = defaultdict(list)
    for attempt in attempts:
        if attempt["phase"] == 0 and attempt["model_generation"] and attempt["output_generation"]:
            key = tuple(attempt[name] for name in ("pid", "physical_swapchain", "model_generation",
                                                   "source_epoch", "source_sequence", "color_version"))
            bases[key].append(attempt)

    runs = []
    for row in sorted(trace.get("sdk_runs", []), key=lambda event: event["qpc"]):
        fields = row["fields"]
        chain, model_generation, epoch, reference, reference_color, source, color, phase, begin, end, result = (
            etw_int(fields.get(name)) for name in ("PhysicalSwapChain", "ModelGeneration", "SourceEpoch",
                "ReferenceSequence", "ReferenceColorVersion", "SourceSequence", "ColorVersion", "Phase",
                "RunBeginQpc", "RunEndQpc", "SdkResult"))
        if not all((chain, model_generation, epoch, reference, reference_color, source, color, phase, begin, end)):
            continue
        if (source != reference + 1 or color <= reference_color or phase < 1 or result is None
                or not 0 < begin <= end <= row["qpc"]):
            continue
        run = dict(pid=row["pid"], tid=row["tid"], physical_swapchain=chain, model_generation=model_generation,
                   source_epoch=epoch, reference_sequence=reference, reference_color_version=reference_color,
                   source_sequence=source, color_version=color, phase=phase, run_begin_qpc=begin,
                   run_end_qpc=end, sdk_result=result)
        runs.append(run)
        pair_identity = row["pid"], chain, model_generation, epoch
        left = bases[(*pair_identity, reference, reference_color)]
        right = bases[(*pair_identity, source, color)]
        generations = {base["output_generation"] for base in left + right}
        accepted = [base for base in left if base["dxgi_acceptance"] == "accepted"]
        if not right or len(generations) != 1 or len(accepted) != 1:
            continue
        base = accepted[0]
        accept_qpc = base["dxgi_end_qpc"]
        if any(candidate["dxgi_acceptance"] == "unknown"
               and (candidate["present_begin_qpc"] or 0) < accept_qpc for candidate in left):
            continue
        run.update(output_generation=base["output_generation"], reference_base_dxgi_begin_qpc=base["dxgi_begin_qpc"],
                   reference_base_accept_qpc=accept_qpc, reference_base_displayed_qpc=base["displayed_qpc"],
                   run_before_reference_accept=(begin < accept_qpc if begin != accept_qpc else None),
                   reference_base_busy_attempts=[dict(begin_qpc=attempt["dxgi_begin_qpc"], end_qpc=attempt["dxgi_end_qpc"])
                       for attempt in left if attempt["dxgi_acceptance"] == "busy" and attempt["dxgi_end_qpc"] <= accept_qpc])
    return runs


def reduce_vfg_timeline(trace, displays=None):
    indexed_calls = index_dxgi_presents(trace["dxgi"])
    intake_rows = trace.get("intake", [])
    application_calls = index_application_presents(trace.get("application", []), include_bridge_b_only=bool(intake_rows))
    intake_calls = defaultdict(list)
    for row in intake_rows:
        fields = row["fields"]
        chain, epoch, sequence, arrival, accepted = (etw_int(fields.get(name)) for name in
            ("PhysicalSwapChain", "SourceEpoch", "SourceSequence", "SourceArrivalQpc", "IntakeQpc"))
        if chain and None not in (epoch, sequence) and arrival and accepted and arrival <= accepted <= row["qpc"]:
            intake_calls[row["pid"], chain, epoch, sequence, arrival].append((row["tid"], accepted))
    native_counts = Counter((row["pid"], row["swapchain"], row["qpc"]) for row in trace["dxgi"]
                            if row["id"] in DXGI_START)
    attempts = []
    matches = []
    work_by_batch = defaultdict(list)
    pacing_by_fence = defaultdict(list)
    for row in sorted(trace.get("pacing", []), key=lambda event: event["qpc"]):
        fields = row["fields"]
        fence, value = (etw_int(fields.get(label)) for label in ("Fence", "Value"))
        if fence and value and etw_int(fields.get("HResult")) == 0:
            pacing_by_fence[row["pid"], fence].append((row["qpc"], value, fields.get("Forced") in ("true", "1")))
    work_flags = ("InputPackedOnCopyQueue", "FirstPhaseCalibration", "OnlinePixelWitnessAvailable")
    for row in trace.get("work", []):
        fields = {name: etw_int(value) or None for name, value in row["fields"].items()
                  if name not in work_flags}
        for name in work_flags:
            value = row["fields"].get(name)
            if value in ("true", "false", "1", "0"):
                fields[name] = value in ("true", "1")
        key = (row["pid"], fields.get("WindowGeneration"), fields.get("InputFence"), fields.get("InputFenceValue"))
        if trace["valid"] and all(key):
            work_by_batch[key].append(dict(fields, tid=row["tid"], event_qpc=row["qpc"]))
    for row in sorted(trace["attempts"], key=lambda value: value["qpc"]):
        fields = row["fields"]

        def get(name):
            return etw_int(fields.get(name))

        chain, generation, epoch, sequence = (get(name) for name in VFG_SOURCE_FIELDS)
        phase, multiplier = get("Phase"), get("Multiplier")
        begin, end = get("PresentBeginQpc"), get("PresentEndQpc")
        fence_value, completed = get("InputFenceValue") or None, get("InputFenceCompletedAtClose")
        phase_close = get("PhaseCloseQpc") or None
        arrival = get("SourceArrivalQpc") or None
        pacing_fence, pacing_value = (get(name) or None for name in ("QueuedPresentFence", "QueuedPresentFenceValue"))
        release_qpc, forced = None, None
        if trace["valid"] and arrival and pacing_fence and pacing_value:
            for signal_qpc, signal_value, is_forced in pacing_by_fence[row["pid"], pacing_fence]:
                if signal_qpc >= arrival and signal_value >= pacing_value:
                    release_qpc, forced = signal_qpc, is_forced
                    break
        close_reason = VFG_CLOSE_REASONS.get(get("PhaseCloseReason")) if phase_close else None
        image_value = get("ImageFenceValue") or None
        fence_at_close = None
        if phase_close and fence_value and completed is not None:
            fence_at_close = ("device_removed" if completed == (1 << 64) - 1 else
                              "reached" if completed >= fence_value else "pending")
        worker_finished = fields.get("WorkerFinishedAtClose")
        status = dict(pid=row["pid"], tid=row["tid"], physical_swapchain=chain, window_generation=generation,
                      model_generation=get("ModelGeneration") or None, output_generation=get("OutputGeneration") or None,
                      source_epoch=epoch, source_sequence=sequence, phase=phase, multiplier=multiplier,
                      color_version=get("ColorVersion"), reference_sequence=get("ReferenceSequence") or None,
                      event_qpc=row["qpc"], present_begin_qpc=begin, present_end_qpc=end,
                      present_ordinal=get("PresentOrdinal") or None, physical_buffer_index=get("PhysicalBufferIndex"),
                      hresult=get("HResult"), present_flags=get("PresentFlags"), sync_interval=get("SyncInterval"),
                      output_limit_fps=get("OutputLimitFps"), output_limit_owner=get("OutputLimitOwner"),
                      output_limit_wait_count=get("OutputLimitWaitCount"),
                      source_arrival_qpc=arrival, preparation=get("Preparation"),
                      queued_present_fence=pacing_fence, queued_present_fence_value=pacing_value,
                      queued_present_target_from_arrival_us=get("QueuedPresentTargetFromArrivalUs") if pacing_value else None,
                      queued_present_release_qpc=release_qpc, queued_present_release_forced=forced,
                      image_ready_qpc=get("ImageReadyQpc") or None, copy_fence=get("CopyFence") or None,
                      online_pixel_witness_available={"true": True, "false": False, "1": True, "0": False}.get(
                          fields.get("OnlinePixelWitnessAvailable")),
                      copy_fence_value=get("CopyFenceValue") or None, input_fence=get("InputFence") or None,
                      phase_close_qpc=phase_close, phase_close_reason=close_reason,
                      last_phase_wait_wake_qpc=get("LastPhaseWaitWakeQpc") or None,
                      last_wait_phase=get("LastWaitPhase") or None,
                      considered_phase_mask=get("ConsideredPhaseMask"),
                      reachable_phase_mask=get("ReachablePhaseMask"),
                      reachable_base=fields.get("ReachableBase") in ("true", "1") if "ReachableBase" in fields else None,
                      rolling_plan=fields.get("UsedRollingPlan") in ("true", "1") if "UsedRollingPlan" in fields else None,
                      fixed_opportunity=fields.get("FixedOpportunity") in ("true", "1") if "FixedOpportunity" in fields else None,
                      observed_cadence=fields.get("ObservedCadence") in ("true", "1") if "ObservedCadence" in fields else None,
                      opportunity_from_arrival_us=get("OpportunityFromArrivalUs") if get("OpportunityWidthUs") else None,
                      opportunity_width_us=get("OpportunityWidthUs") or None,
                      natural_base_from_arrival_us=get("NaturalBaseFromArrivalUs") if get("OpportunityWidthUs") else None,
                      base_first_opportunity_from_arrival_us=get("BaseFirstOpportunityFromArrivalUs")
                      if fields.get("HasBaseFirstOpportunity") in ("true", "1") else None,
                      optional_hold_count=get("OptionalHoldCount"),
                      remaining_phase_mask_at_close=get("RemainingPhaseMaskAtClose") if phase_close else None,
                      phase_deadline_from_arrival_us=get("PhaseDeadlineFromArrivalUs"),
                      phase_target_from_arrival_us=get("PhaseTargetFromArrivalUs"),
                      base_prepared_qpc=get("BasePreparedQpc") or None,
                      complete_base_fence=get("CompleteBaseFence") or None,
                      complete_base_fence_value=get("CompleteBaseFenceValue") or None,
                      complete_base_fence_completed_at_plan=get("CompleteBaseFenceCompletedAtPlan"),
                      base_target_from_arrival_us=get("BaseTargetFromArrivalUs") or None,
                      base_pacing_wait_us=get("BasePacingWaitUs") if phase == 0 else None,
                      previous_phase_scanned_qpc=get("PreviousPhaseScannedQpc") or None,
                      previous_phase_reported_qpc=get("PreviousPhaseReportedQpc") or None,
                      previous_phase_reported_ordinal=get("PreviousPhaseReportedOrdinal") or None,
                      base_feedback_probes=get("BaseFeedbackProbes") if phase == 0 else None,
                      phase_feedback_ordinal=get("PhaseFeedbackOrdinal") or None,
                      deferred_for_predecessor_mask=get("DeferredForPredecessorMask") if phase == 0 else None,
                      skipped_for_predecessor_mask=get("SkippedForPredecessorMask") if phase == 0 else None,
                      input_cpu_observed_at_close_qpc=get("InputReadyAtCloseQpc") or None,
                      input_fence_value=fence_value,
                      input_fence_completed_at_close=completed if phase_close and fence_value else None,
                      input_fence_at_close=fence_at_close, late_pacing_us=get("LatePacingUs"),
                      image_fence=get("ImageFence") or None, image_fence_value=image_value,
                      image_fence_completed_at_present=get("ImageFenceCompletedAtPresent") if image_value else None,
                      submitted_phase_mask_at_close=get("SubmittedPhaseMaskAtClose") if phase_close else None,
                      ready_phase_mask_at_close=get("ReadyPhaseMaskAtClose") if phase_close else None,
                      duplicate_phase_mask_at_close=get("DuplicatePhaseMaskAtClose") if phase_close else None,
                      accepted_phase_mask=get("AcceptedPhaseMask") if phase_close else None,
                      busy_phase_mask=get("BusyPhaseMask") if phase_close else None,
                      worker_finished_at_close={"true": True, "false": False, "1": True, "0": False}.get(worker_finished)
                      if phase_close else None,
                      dxgi_acceptance="unknown", display_status="unknown", displayed_qpc=None,
                      presentmon_render_complete_qpc=None, display_phase=None)
        if phase == 0 and (balanced_tail_probe := get("BalancedTailBaseProbeFromArrivalUs")):
            status["balanced_tail_base_probe_from_arrival_us"] = balanced_tail_probe
        if phase == 0 and status["input_fence"] and fence_value:
            phases = work_by_batch.get((row["pid"], generation, status["input_fence"], fence_value))
            if phases:
                status["worker_phases"] = sorted(phases, key=lambda event: event["Phase"])
        if trace["valid"] and phase == 0:
            producer, producer_value, producer_completed = (
                get(name) for name in ("FinalColorProducerFence", "FinalColorProducerValue", "FinalColorProducerCompletedAtArrival"))
            if producer and producer_value and producer_completed is not None:
                status["final_color_producer"] = dict(
                    fence=producer, value=producer_value, completed_at_arrival=producer_completed,
                    separate_host_layer={"true": True, "false": False, "1": True, "0": False}.get(fields.get("SeparateHostLayer")))
        attempts.append(status)
        valid_identity = (chain and row["tid"] and None not in (generation, epoch, sequence, phase, multiplier)
                          and 0 <= phase < multiplier and (phase == 0 or status["reference_sequence"]))
        candidates = []
        if trace["valid"] and valid_identity and begin and end and begin <= end <= row["qpc"]:
            stamps, calls = indexed_calls.get((row["pid"], row["tid"], chain), ([], []))
            candidates = calls[bisect_left(stamps, begin):bisect_right(stamps, end)]
        matches.append(candidates)

    candidate_counts = Counter(id(call) for candidates in matches for call in candidates)
    accepted_by_phase = defaultdict(list)
    for attempt, candidates in zip(attempts, matches, strict=True):
        attempt["dxgi_candidates"] = len(candidates)
        if len(candidates) != 1 or candidate_counts[id(candidates[0])] != 1:
            continue
        call = candidates[0]
        stop = call["end"]
        if not stop or stop["qpc"] > attempt["present_end_qpc"]:
            continue
        native = call["begin"]
        if any(native.get(label) is not None and native[label] != attempt[field]
               for label, field in (("flags", "present_flags"), ("sync_interval", "sync_interval"))):
            continue
        result = stop["result"]
        if result is None or attempt["hresult"] is None or (result ^ attempt["hresult"]) & 0xffffffff:
            continue
        if attempt["present_flags"] is None:
            continue
        result &= 0xffffffff
        start = native["qpc"]
        attempt.update(dxgi_begin_qpc=start, dxgi_end_qpc=stop["qpc"],
                       dxgi_acceptance=("test" if attempt["present_flags"] & 1 else
                                        "accepted" if result == 0 else
                                        "busy" if result == 0x887a000a else "not_accepted"))
        if attempt["dxgi_acceptance"] != "accepted":
            continue
        if attempt["phase"] == 0:
            pid, chain, epoch, sequence, arrival = (attempt[name] for name in
                ("pid", "physical_swapchain", "source_epoch", "source_sequence", "source_arrival_qpc"))
            intake = intake_calls.get((pid, chain, epoch, sequence, arrival), ())
            thread, accepted = intake[0] if len(intake) == 1 else (attempt["tid"], None)
            identity = pid, thread, epoch, sequence
            begin = accepted if accepted is not None else attempt["present_begin_qpc"]
            end = accepted if accepted is not None else attempt["present_end_qpc"]
            app = [(name, candidate) for name, physical, candidate in application_calls.get(identity, ())
                   if (physical is None or physical == chain)
                   and candidate["owner_enter_qpc"] <= begin <= end <= candidate["owner_return_qpc"]
                   and (accepted is None or accepted <= attempt["present_begin_qpc"])] if len(intake) < 2 else []
            if len(app) == 1:
                name, candidate = app[0]
                attempt[name] = candidate
                if accepted is not None:
                    attempt["intake_qpc"] = accepted
        generation_key = (("output", attempt["output_generation"]) if attempt["output_generation"] is not None
                          else ("window", attempt["window_generation"]))
        key = (attempt["pid"], attempt["physical_swapchain"], generation_key,
               attempt["source_epoch"], attempt["source_sequence"], attempt["phase"])
        accepted_by_phase[key].append(attempt)
        display_key = attempt["pid"], attempt["physical_swapchain"], start
        display_candidates = displays.get(display_key, []) if displays is not None else []
        if native_counts[display_key] != 1 or len(display_candidates) != 1:
            continue
        display = display_candidates[0]
        if display["Dropped"] == "1":
            attempt["display_status"] = "dropped"
        elif display["Dropped"] == "0" and display["msUntilDisplayed"]:
            delay = Decimal(display["msUntilDisplayed"])
            if delay.is_finite() and delay > 0:
                attempt.update(display_status="displayed", display_mode=display.get("PresentMode"),
                               displayed_qpc=start + round(delay * trace["qpc_frequency"] / 1000))
                try:
                    render = Decimal(display.get("msUntilRenderComplete") or "NaN")
                except InvalidOperation:
                    continue
                if render.is_finite() and 0 < render <= delay:
                    attempt["presentmon_render_complete_qpc"] = start + round(render * trace["qpc_frequency"] / 1000)

    for key, same_phase in accepted_by_phase.items():
        if not key[-1] or len(same_phase) != 1:
            continue
        generated = same_phase[0]
        left = accepted_by_phase.get((*key[:-2], generated["reference_sequence"], 0), [])
        right = accepted_by_phase.get((*key[:-1], 0), [])
        if len(left) == len(right) == 1:
            before, current, after = (row["displayed_qpc"] for row in (left[0], generated, right[0]))
            if None not in (before, current, after) and before < current < after:
                generated["display_phase"] = (current - before) / (after - before)
    return dict(attempts=attempts, sdk_runs=reduce_vfg_sdk_runs(trace, attempts),
                dxgi_acceptance_counts=dict(Counter(row["dxgi_acceptance"] for row in attempts)),
                display_counts=dict(Counter(row["display_status"] for row in attempts)))


@contextmanager
def vfg_work_lease(work):
    if os.name != "nt":
        yield None
        return
    import _winapi
    import msvcrt

    state = read_json(work / "artifact-lifecycle.json")
    read_fd, write_fd = os.pipe()
    owner_handle = None
    reaper = None
    try:
        reader = msvcrt.get_osfhandle(read_fd)
        writer = msvcrt.get_osfhandle(write_fd)
        os.set_handle_inheritable(reader, True)
        os.set_handle_inheritable(writer, True)
        owner_handle = _winapi.OpenProcess(_winapi.SYNCHRONIZE, True, os.getpid())
        startup = subprocess.STARTUPINFO(lpAttributeList={"handle_list": [reader, owner_handle]})
        reaper = subprocess.Popen([sys.executable, "-B", str(Path(__file__).resolve()), "--vfg-work-reaper",
                                   str(work), state["runId"], str(os.getpid()), str(reader), str(owner_handle)],
                                  cwd=work, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                  creationflags=subprocess.CREATE_NO_WINDOW, startupinfo=startup)
        yield writer
    finally:
        os.close(read_fd)
        os.close(write_fd)
        if owner_handle is not None:
            _winapi.CloseHandle(owner_handle)
        if reaper is not None:
            # On normal completion the terminal marker lets the reaper exit
            # without waiting for an interpreter that may have more work.
            try:
                reaper.wait(timeout=2)
            except subprocess.TimeoutExpired:
                pass


def reap_vfg_work(path, run_id, pid, reader, owner_handle):
    import _winapi
    import msvcrt

    work = Path(os.path.abspath(path))
    marker = work / "artifact-lifecycle.json"
    if (not work.is_relative_to(VFG_WORK_ROOT.parent) or work.name != "work"
            or not work.parent.name.startswith("run-")
            or any(output_lifecycle._is_link(item) for item in (marker, work, *work.parents))):
        raise ValueError("expected one registered VFG work directory")
    try:
        with os.fdopen(msvcrt.open_osfhandle(reader, os.O_RDONLY | os.O_BINARY), "rb") as pipe:
            # The analyzer and every launched exporter hold only the write end.
            # EOF means even an exporter started just before job assignment left.
            if pipe.read(1):
                raise ValueError("unexpected data on VFG work lease")
        state = read_json(marker)
        if (state.get("schema"), state.get("runId"), state.get("ownerPid")) != (output_lifecycle.SCHEMA, run_id, pid):
            raise ValueError("VFG work ownership changed")
        if state["status"] == "Running" and not state.get("keepRawArtifacts"):
            _winapi.WaitForSingleObject(owner_handle, _winapi.INFINITE)
            output_lifecycle.recover_orphaned_work(work, run_id, pid)
    finally:
        _winapi.CloseHandle(owner_handle)


def run_vfg_export(argv, output, stderr_path, *, scratch, size_limit=None, lease=None):
    limit = shutil.disk_usage(scratch).free // 2
    if size_limit is not None:
        limit = min(limit, size_limit)
    env = dict(os.environ, TEMP=str(scratch), TMP=str(scratch), TMPDIR=str(scratch))
    job = _WindowsProcessJob() if os.name == "nt" else None
    startup = subprocess.STARTUPINFO(lpAttributeList={"handle_list": [lease]}) if lease is not None else None
    try:
        with stderr_path.open("xb") as stderr, subprocess.Popen(
                argv, cwd=scratch, env=env, stdout=subprocess.DEVNULL, stderr=stderr,
                creationflags=subprocess.CREATE_NO_WINDOW if job is not None else 0, startupinfo=startup) as process:
            assigned = False
            try:
                if job is not None:
                    job.assign(process)
                    assigned = True
                while True:
                    try:
                        result = process.wait(timeout=0.05)
                    except subprocess.TimeoutExpired:
                        result = None
                    try:
                        size = output.stat().st_size
                    except FileNotFoundError:
                        size = 0
                    if size > limit:
                        raise OSError(f"VFG export exceeded its {limit}-byte limit: {output.name}")
                    if result is not None:
                        return result
            except BaseException:
                if process.poll() is None:
                    if not assigned or not job.terminate():
                        process.kill()
                    process.wait()
                raise
    finally:
        if job is not None:
            job.close()


def analyze_vfg_etl(path, pid, presentmon, receipt=None, *, etl_reader=None):
    def digest():
        with path.open("rb") as stream:
            return hashlib.file_digest(stream, "sha256").hexdigest()

    sha256 = digest()
    if receipt is not None and (receipt.get("pid") != pid or receipt.get("etl_sha256", "").lower() != sha256):
        raise ValueError("VFG capture receipt does not match the PID and ETL hash")
    exporter = {"kind": "tracerpt"}
    if etl_reader is not None:
        etl_reader = etl_reader.resolve(strict=True)
        with etl_reader.open("rb") as stream:
            exporter = {"kind": "filtered_etw", "sha256": hashlib.file_digest(stream, "sha256").hexdigest()}
    if any(output_lifecycle._is_link(parent) for parent in (VFG_WORK_ROOT, *VFG_WORK_ROOT.parents)):
        raise ValueError("VFG analysis work directory crosses a reparse point")
    VFG_WORK_ROOT.mkdir(parents=True, exist_ok=True)
    # finish() maintains its parent. Give each analysis a private parent so
    # releasing this work cannot visit other analyses or captures.
    work = Path(mkdtemp(prefix="run-", dir=VFG_WORK_ROOT)) / "work"
    output_lifecycle.initialize(work)
    xml, csv_path = work / "trace.xml", work / "display.csv"
    with ExitStack() as lifetime:
        status = "Failed"
        try:
            output_lifecycle.register_disposable(work, [xml, csv_path])
            scratch = output_lifecycle.register_private_scratch(work, "scratch")
            print(f"VFG analysis work: {work}", file=sys.stderr, flush=True)
            lease = lifetime.enter_context(vfg_work_lease(work))
            if etl_reader is None:
                command = ["tracerpt.exe", str(path), "-o", str(xml), "-of", "XML", "-rts", "-lr", "-y"]
                try:
                    result = run_vfg_export(command, xml, work / "etl-export.log",
                                            scratch=scratch, size_limit=TRACERPT_XML_LIMIT, lease=lease)
                except OSError as error:
                    raise OSError(f"{error}. Use --vfg-etl-reader for large ETLs.") from error
            else:
                command = [str(etl_reader), str(path), str(pid), str(xml)]
                result = run_vfg_export(command, xml, work / "etl-export.log", scratch=scratch, lease=lease)
            if result != 0:
                raise subprocess.CalledProcessError(result, command)
            trace = read_vfg_trace(xml, pid)
            if receipt is not None:
                if receipt.get("qpc_frequency") != trace["qpc_frequency"]:
                    raise ValueError("VFG capture receipt does not match the ETL QPC frequency")
                trace["process_created_filetime"] = receipt.get("created")
                trace["hwnd"] = receipt.get("hwnd")
            displays = None
            display_export = "not_requested"
            if presentmon:
                result = run_vfg_export([str(presentmon), "--etl_file", str(path), "--process_id", str(pid),
                                         "--output_file", str(csv_path), "--qpc_time", "--v1_metrics", "--no_console_stats"],
                                        csv_path, work / "presentmon-export.log", scratch=scratch, lease=lease)
                display_export = "failed" if result else "no_rows"
                if not result and csv_path.exists():
                    displays = read_vfg_display(csv_path, pid)
                    display_export = "read" if displays else "no_rows"
            if digest() != sha256:
                raise ValueError("ETL changed during offline export")
            timeline = reduce_vfg_timeline(trace, displays)
            timeline["display_export"] = display_export
            timeline["display_scope"] = "PresentMon displayed event on the matched DXGI present"
            status = "Passed"
        finally:
            # Mark terminal before releasing the reaper's write lease.
            output_lifecycle.finish(work, status)
    identity = {key: value for key, value in trace.items()
                if key not in ("attempts", "work", "pacing", "application", "intake", "dxgi")}
    return dict(schema="nr_fg_timing_1",
                trace=dict(identity, sha256=sha256, native_dxgi_events=len(trace["dxgi"]), exporter=exporter),
                analysis_work_receipt=str(work / "artifact-lifecycle.json"), vfg_timeline=timeline)


def analyze(trace_path, benchmark_path=None):
    trace = read_trace(trace_path)
    batches = execute_batches(trace)
    result = dict(schema="nr_fg_timing_1", trace=dict(sha256=trace["sha256"], pid=trace["header"]["pid"],
                  qpc_frequency=trace["header"]["qpc_frequency"], valid=trace["valid"], losses=trace["losses"],
                  dxgkrnl_requested=trace["header"].get("dxgkrnl_requested"),
                  dxgkrnl_enabled=trace["terminal"].get("dxgkrnl_enabled"),
                  missing_fields=trace["terminal"].get("missing_fields")), native_execute_batches=len(batches))
    if benchmark_path:
        benchmark = read_json(benchmark_path)
        if benchmark.get("pid") != trace["header"]["pid"]:
            raise ValueError("Trace and benchmark belong to different processes")
        result["successful_sr"] = source_metrics(benchmark)
    return result, trace, batches


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--trace", type=Path)
    source.add_argument("--vfg-etl", type=Path, help="Read an existing VFG ETL without starting a capture")
    parser.add_argument("--vfg-pid", type=int, help="PID from the VFG capture receipt")
    parser.add_argument("--vfg-receipt", type=Path, help="Existing sealed ETW capture receipt with PID and ETL SHA-256")
    parser.add_argument("--vfg-etl-reader", type=Path, help="Filtered reader executable accepting ETL, PID and XML output")
    parser.add_argument("--presentmon", type=Path, help="PresentMon executable for offline display attribution")
    parser.add_argument("--benchmark", type=Path)
    parser.add_argument("--observation", type=Path)
    parser.add_argument("--cadence", type=Path)
    parser.add_argument("--service", type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if args.vfg_etl:
        if not args.vfg_pid or args.vfg_pid < 0 or any((args.benchmark, args.observation, args.cadence, args.service)):
            parser.error("--vfg-etl requires a positive --vfg-pid and runs separately from the XeFG inputs")
        result = analyze_vfg_etl(args.vfg_etl.resolve(), args.vfg_pid,
                                 args.presentmon.resolve() if args.presentmon else None,
                                 read_json(args.vfg_receipt) if args.vfg_receipt else None, etl_reader=args.vfg_etl_reader)
        write_result(args.output, result)
        return
    if args.vfg_pid is not None or args.vfg_receipt or args.presentmon or args.vfg_etl_reader:
        parser.error("--vfg-pid, --vfg-receipt, --vfg-etl-reader and --presentmon apply to --vfg-etl")
    if args.service and not args.cadence:
        parser.error("--service requires --cadence to select the measured phase windows")
    result, trace, batches = analyze(args.trace, args.benchmark)
    if args.observation:
        state = read_json(args.observation)["state"]
        if state.get("pid") != trace["header"]["pid"]:
            raise ValueError("Trace and recording observations belong to different processes")
        observation = state["edit_reuse"]["fg_observation"]
        result["observations"] = observation_metrics(trace, batches, observation)
    if args.cadence:
        cadence = read_json(args.cadence)
        if cadence["pid"] != trace["header"]["pid"]:
            raise ValueError("Trace and phase windows belong to different processes")
        phases = cadence["phases"]
        result["sdk_windows"] = {phase["name"]: sdk_metrics(phase) for phase in phases}
        result["display_events"] = {}
        for phase in phases:
            path = args.cadence.parent / (phase["name"] + "-display.csv")
            if path.exists():
                result["display_events"][phase["name"]] = display_metrics(path, phase, trace["header"]["qpc_frequency"], trace["header"]["pid"])
        if args.service:
            receipt = cadence["service_export"]
            if not re.fullmatch(rf"control-mask-{cadence['pid']}-[0-9]+-[0-9]+\.json", receipt["name"]):
                raise ValueError("Service export filename belongs to a different process")
            if hashlib.sha256(args.service.read_bytes()).hexdigest().lower() != receipt["sha256"].lower():
                raise ValueError("Service export differs from the captured receipt")
            service = read_json(args.service)
            if service.get("scope") != "xefg_single_backbuffer_service" or service.get("status") != "terminal":
                raise ValueError("Expected a terminal XeFG single-Backbuffer service export")
            result["present_service"] = service_metrics(service, phases)
    write_result(args.output, result)


def write_result(path, result):
    with path.open("x", encoding="utf-8") as output:
        json.dump(result, output, ensure_ascii=False, indent=2)
        output.write("\n")


if __name__ == "__main__":
    if len(sys.argv) == 7 and sys.argv[1] == "--vfg-work-reaper":
        reap_vfg_work(sys.argv[2], sys.argv[3], *map(int, sys.argv[4:]))
    else:
        main()
