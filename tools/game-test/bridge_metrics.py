"""Reduce bridge JSONL and optional NPM1 receipts, without starting a collector.

Frames are retired by GPU slot, so use the carrier's acquisition order. A
Present return is a CPU timestamp. Only the selected output's ETW receipts can
contribute displayed frames. No nearest-timestamp matching is performed.

display.available requires a common monotonic clock. The disjoint hardware
(whole refresh) and os_only (OS endpoint) cohorts use original NPM1 stamps.
Their event cadence describes observations of that cohort, not total output
FPS. hardware_fps counts only observed H intervals excluding marked repeats,
within a single visible run at a time. It can be sparse in mixed samples.
Present-to-endpoint excludes input processing and is never PCL.
source_to_hardware requires a single native Present start inside its carrier
call, a successful call, and a unique whole refresh in the same visible epoch.
U stays unclassified. No input timestamp is used in that interval.
"""
import argparse
import json
from bisect import bisect_right
from collections import Counter, defaultdict
from math import ceil, isfinite
from pathlib import Path
from statistics import mean
from typing import NamedTuple

from reflex_timing import _distribution


IDENTITY = ("source_pid", "processor_pid", "generation", "session_qpc")
TIMES = ("source_qpc", "source_submitted_qpc", "acquired_qpc", "submitted_qpc", "presented_qpc")
COUNTERS = ("attempted", "submitted", "busy", "replaced", "presented", "superseded", "records_written", "records_dropped")
PROCESS = {"private_commit_bytes": 1, "working_set_bytes": 1, "total_bytes": 2, "free_bytes": 2,
           "largest_free_bytes": 2, "committed_bytes": 2, "free_regions": 2, "fragmentation_permille": 4}
GPU = {"local_usage": 1, "local_budget": 1, "nonlocal_usage": 2, "nonlocal_budget": 2}


def _positive(value):
    return type(value) is int and 0 < value < 2**64


def validate_output(session, row):
    """A successful Carrier rebuild is a boundary, never a displayed frame."""
    if (any(not _positive(row.get(k)) or row[k] != session[k]
            for k in (*IDENTITY, "source_window", "output_window"))
            or not all(_positive(row.get(k)) for k in ("display_epoch", "sequence", "qpc"))
            or row["qpc"] < session["session_qpc"] or ("phase" in row and row["phase"] not in ("source", "created", "visible"))
            or type(row.get("flags")) is not int or not 0 <= row["flags"] < 2**32
            or type(row.get("hr")) is not int or row["hr"] != 0):
        raise ValueError("Invalid or failed Carrier output rebuild")


def validate_output_step(previous, row):
    """A legacy rebuild is atomic. A phased rebuild has exactly three ordered edges."""
    phase = row.get("phase")
    prior = previous.get("phase") if previous else None
    continuing = prior in ("source", "created")
    if ((prior == "source") != (phase == "created") or (prior == "created") != (phase == "visible")
            or previous and row["qpc"] <= previous["qpc"]
            or continuing and (row["display_epoch"] != previous["display_epoch"] + 1
                               or row["sequence"] < previous["sequence"])):
        raise ValueError("Unordered Carrier output phases")


def validate_handoff(edges, frames):
    """A hidden Present can retire after the first visible frame on the replacement chain."""
    source, created, visible = edges
    if (source["sequence"] != created["sequence"]
            or not source["flags"] == created["flags"] == visible["flags"]):
        raise ValueError("Output request changed during Carrier handoff")
    hidden = []
    for frame in frames:
        epoch = frame.get("display_epoch")
        submitted, presented = frame.get("submitted_qpc"), frame.get("presented_qpc")
        if not _positive(submitted) or not _positive(presented) or not _positive(frame.get("sequence")):
            raise ValueError("Invalid submission clock during output handoff")
        if (epoch == source["display_epoch"] - 1 and (frame["sequence"] >= source["sequence"] or presented >= source["qpc"])
                or epoch == visible["display_epoch"] and (frame["sequence"] <= visible["sequence"] or submitted < visible["qpc"])):
            raise ValueError("Visible Carrier frame crossed a handoff boundary")
        if (epoch not in (source["display_epoch"], created["display_epoch"])
                and (presented < source["qpc"] or submitted >= visible["qpc"])):
            continue
        if (epoch != created["display_epoch"] or frame.get("visible") is not False
                or frame.get("redraw") is not False or frame.get("editing") is not False
                or type(frame.get("present_result")) is not int or frame["present_result"] != 0
                or not created["qpc"] <= submitted <= presented < visible["qpc"]
                or not created["sequence"] <= frame["sequence"] <= visible["sequence"]):
            raise ValueError("Invalid hidden Carrier submission during output handoff")
        hidden.append(frame)
    hidden.sort(key=lambda f: f["submitted_qpc"])
    if (not hidden or hidden[-1]["sequence"] != visible["sequence"]
            or any(a["sequence"] >= b["sequence"] or a["presented_qpc"] > b["submitted_qpc"]
                   for a, b in zip(hidden, hidden[1:]))):
        raise ValueError("Missing or ambiguous successful hidden Carrier frame")
    return dict(source_qpc=source["qpc"], created_qpc=created["qpc"], visible_qpc=visible["qpc"],
                source_epoch=source["display_epoch"], created_epoch=created["display_epoch"],
                visible_epoch=visible["display_epoch"], hidden_frames=len(hidden),
                source_sequence=source["sequence"], flags=source["flags"],
                first_hidden_submit_qpc=hidden[0]["submitted_qpc"], last_hidden_return_qpc=hidden[-1]["presented_qpc"],
                last_hidden_sequence=hidden[-1]["sequence"], steady_state=False)


def validate_hot_handoffs(sample, metrics):
    """Reconcile protected write receipts and visible epochs with the sealed diagnostic stream."""
    transitions = metrics.get("output_handoffs", [])
    recorded = sample.get("output_handoffs", [])
    edges = sample.get("output_rebinds", [])
    epoch = sample["display_epoch"]
    if (metrics.get("atomic_rebinds") or len(transitions) != len(recorded) or len(edges) != 3 * len(transitions)
            or not _positive(epoch) or not metrics["diagnostics_complete"]):
        raise ValueError("Missing protected output handoff evidence")
    epochs = [epoch]
    for index, (actual, receipt) in enumerate(zip(transitions, recorded)):
        triplet = edges[index * 3:index * 3 + 3]
        for edge, phase in zip(triplet, ("source", "created", "visible")):
            validate_output(metrics["session"], edge)
            if (edge.get("type") != "output" or edge.get("phase") != phase or edge["flags"] != actual["flags"]
                    or edge["display_epoch"] != actual[phase + "_epoch"] or edge["qpc"] != actual[phase + "_qpc"]
                    or edge["sequence"] != actual["last_hidden_sequence" if phase == "visible" else "source_sequence"]
                    or edge.get("preceding_request_id") != receipt["preceding_request_id"]):
                raise ValueError("Protected handoff differs from bridge diagnostics")
        event = next((item for item in reversed(sample["hot_settings"]) if item["sent_qpc"] <= actual["visible_qpc"]), None)
        if (not event or event["sent_qpc"] > actual["source_qpc"] or event["sent_epoch"] != epoch
                or event["request_id"] != receipt["preceding_request_id"] or event["receipt"]["status"] != "applied"
                or any(receipt.get(k) != v for k, v in actual.items()) or actual["source_epoch"] != epoch + 1):
            raise ValueError("Unbound protected output transition")
        epoch = actual["visible_epoch"]
        epochs.append(epoch)
    if (sample.get("final_display_epoch", sample["display_epoch"]) != epoch
            or [item["display_epoch"] for item in metrics["output_intervals"]] != epochs):
        raise ValueError("Visible epoch gap or rollback during protected hot capture")


def source_handoff_scans(session, handoff, source, carrier, segments):
    """Join independent whole refreshes only on the target HWND and within each known route."""
    hz = session["frequency"]
    for wire, key in ((source, "source_pid"), (carrier, "processor_pid")):
        if wire["reason"] or (wire["pid"], wire["hz"]) != (session[key], hz):
            raise ValueError("Invalid handoff collector PID, frequency or loss status")
    start, stop = handoff["source_qpc"], handoff["visible_qpc"]
    hwnd = session["source_window"]
    packets = [p for p in source["packets"] if start <= p.start < stop]
    target = [p for p in packets if p.hwnd == hwnd and p.chain]
    nonhardware = [p for p in packets if not any(d.hardware for d in p.displays)]
    result = dict(available=False, steady_state=False, scope="source_window_during_handoff",
                  start_qpc=start, end_qpc=stop, source_packets=len(packets), matching_hwnd_packets=len(target),
                  unbound_nonhardware_packets=sum(not p.hwnd for p in nonhardware),
                  conflicting_nonhardware_packets=sum(p.hwnd not in (0, hwnd) for p in nonhardware),
                  outcomes=dict(Counter(p.outcome for p in target)))
    chains = {p.chain for p in target if p.outcome == "S" and p.displays}
    if len(chains) != 1:
        return dict(result, reason="ambiguous_source_chain" if chains else "no_source_displays")
    chain, = chains
    other = [p for p in packets if p.chain == chain and p.hwnd != hwnd]
    # A DXGI call can lack an HWND. Never attach those U/D/OS-only
    # packets to a window. An unknown hardware owner is still ambiguous.
    if any(p.hwnd or any(d.hardware for d in p.displays) for p in other):
        return dict(result, reason="source_chain_window_conflict")
    receipts = [(p.start, d) for p in target if p.outcome == "S" and p.chain == chain
                for d in p.displays]
    if any(stamp > d.stamp or d.direct_source or d.token or d.role != "U" for stamp, d in receipts):
        raise ValueError("Unexpected source display attribution or clock")
    # Present and scanout can straddle the handoff. Account for those
    # receipts without extending the duration of the source route.
    scans = [d for _, d in receipts if d.stamp < stop]
    outside = [d for _, d in receipts if d.stamp >= stop]
    hardware = [d for d in scans if d.hardware]
    result.update(chain=chain, hardware=len(hardware), os_only=len(scans) - len(hardware),
                  outside_handoff_hardware=sum(d.hardware for d in outside),
                  outside_handoff_os_only=sum(not d.hardware for d in outside))
    if not hardware:
        return dict(result, reason="no_source_hardware_receipt")
    if (len({d.plane for d in hardware}) != 1
            or any(b.stamp <= a.stamp for a, b in zip(hardware, hardware[1:]))):
        return dict(result, reason="ambiguous_source_plane_or_clock")
    stamps = [d.stamp for d in hardware]
    result.update(available=True, first_hardware_qpc=stamps[0], last_hardware_qpc=stamps[-1],
                  plane=hardware[0].plane, hardware_between_hidden_polls=sum(
                      handoff.get("first_hidden_window_qpc", stop) <= stamp <= handoff.get("last_hidden_window_qpc", start)
                      for stamp in stamps))
    endpoints = []
    for epoch, select in ((handoff["source_epoch"] - 1, max), (handoff["visible_epoch"], min)):
        part = next((s for s in segments if s["display_epoch"] == epoch and s["available"]), None)
        if not part:
            break
        anchors = [d.stamp for p in carrier["packets"] if p.hwnd == session["output_window"]
                   and p.chain == part["chain"] and p.outcome == "S" and part["first_submit_qpc"] <= p.start
                   for d in p.displays if d.hardware and d.plane[0] == hardware[0].plane[0]
                   and p.start <= d.stamp < part["last_present_return_qpc"]]
        if anchors:
            endpoints.append(select(anchors))
    if len(endpoints) == 2:
        joined = [endpoints[0], *stamps, endpoints[1]]
        result.update(previous_carrier_qpc=joined[0], next_carrier_qpc=joined[-1],
                      maximum_observed_gap_ms=max(b - a for a, b in zip(joined, joined[1:])) * 1000 / hz)
    else:
        result["gap_unavailable"] = "missing_matching_carrier_hardware_endpoints"
    return result


def _cadence(segments, hz):
    # Match the F11 window: nearest-rank P95 and the mean slowest 1% of
    # intervals, with at least 100 intervals before publishing a low.
    gaps = [b - a for stamps in segments for a, b in zip(stamps, stamps[1:])]
    valid = bool(gaps) and min(gaps) > 0
    gaps.sort()
    worst = gaps[-ceil(len(gaps) / 100):]
    return dict(frames=sum(map(len, segments)), intervals=len(gaps),
                fps=hz / mean(gaps) if valid else None,
                one_percent_low=hz / mean(worst) if valid and len(gaps) >= 100 else None,
                p95_ms=gaps[ceil(.95 * len(gaps)) - 1] * 1000 / hz if valid else None)


def _memory(rows, name, fields):
    result = {}
    for field, bit in fields.items():
        values = []
        for row in rows:
            sample = row.get(name)
            if not isinstance(sample, dict) or not sample.get("valid", 0) & bit:
                continue
            value = sample.get(field)
            if type(value) is int and value >= 0:
                values.append(value)
        result[field] = (dict(n=len(values), first=values[0], last=values[-1], min=min(values), max=max(values))
                         if values else None)
    return result


def _resources(samples, start, end):
    rows = [r for r in samples if start <= r["qpc"] <= r["end_qpc"] < end]
    result = dict(n=len(rows), source=_memory(rows, "source", PROCESS), processor=_memory(rows, "processor", PROCESS),
                  source_gpu=_memory(rows, "source_gpu", GPU), processor_gpu=_memory(rows, "processor_gpu", GPU),
                  sampled_source_callback=_distribution([r["source_us"] / 1000 for r in rows
                                                         if type(r.get("source_us")) is int and r["source_us"] >= 0]))
    if not rows:
        return dict(result, counters=None)
    # Counters are asynchronous observations. Never prorate them to a cut
    # window or subtract counters across a process or resource generation.
    cumulative = start == 0 and end == 2**64 and rows[-1].get("final") is True
    result.update(begin_qpc=rows[0]["qpc"], end_qpc=rows[-1]["end_qpc"],
                  status=rows[-1].get("status"), error=rows[-1].get("error"))
    if not cumulative and len(rows) < 2:
        return dict(result, counters=None)
    counters = {}
    for key in COUNTERS:
        values = [r.get(key) for r in rows]
        if not all(type(v) is int and v >= 0 for v in values) or any(b < a for a, b in zip(values, values[1:])):
            counters[key] = None
        else:
            counters[key] = values[-1] - (0 if cumulative else values[0])
    return dict(result, counters=counters, counter_scope="session" if cumulative else "between_memory_samples")


class Receipt(NamedTuple):
    stamp: int
    os_stamp: int
    hardware: bool
    role: str
    plane: tuple
    token: int
    phase: int
    count: int
    present_id: int = -1
    direct: bool = False
    direct_source: tuple | None = None


class Packet(NamedTuple):
    chain: int
    start: int
    outcome: str
    hwnd: int
    displays: list


def _receipt(fields, chain, start, count, batch=0, hwnd=0, outcome=None):
    if (len(fields) not in (12, 15, 16, 21) or fields[:2] != ["NPM1", "D"]
            or int(fields[2]) != chain or int(fields[3]) != start
            or fields[8] not in ("H", "O") or fields[5] not in ("B", "G", "R", "U")):
        raise ValueError("unpaired NPM1 display receipt")
    stamp, role, raw, hardware = int(fields[4]), fields[5], int(fields[7]), fields[8] == "H"
    source, layer, present = map(int, fields[9:12])
    token, phase, size = map(int, fields[12:15]) if len(fields) >= 15 else (0, 0, 0)
    os_stamp = int(fields[15]) if len(fields) >= 16 else (0 if hardware else stamp)
    if (not _positive(stamp) or min(raw, int(fields[6]), os_stamp) < 0 or (not hardware and stamp != os_stamp)
            or (hardware and min(source, layer, present) < 0)
            or min(source, layer) < -2 or present < -1 or (min(source, layer) < 0 and source != layer)):
        raise ValueError("invalid NPM1 display clock or plane")

    # A raw unknown is not an application frame. A writer or a complete SDK
    # phase annotation can refine it, never overrule contradictory evidence.
    raw_role = {2: "B", 3: "R", 50: "G", 100: "G"}.get(raw)
    evidence = [raw_role] if raw_role else []
    if token:
        if token < 0 or not 1 <= phase <= size <= 256:
            raise ValueError("invalid NPM1 phase")
        evidence.append("B" if phase == size else "G")
    elif phase or size:
        raise ValueError("NPM1 phase without token")
    writer = 0
    direct_source = None
    if len(fields) == 21:
        writer, epoch, sequence, writer_phase, backend = map(int, fields[16:])
        if writer:
            if (count != 1 or backend not in (1, 2, 3, 4, 5, 6) or writer not in (1, 2)
                    or (backend == 4 and (not epoch or not sequence or writer_phase > 1))
                    or min(epoch, sequence, writer_phase) < 0 or (writer == 1) != (writer_phase == 0)):
                raise ValueError("invalid NPM1 writer receipt")
            if backend in (5, 6):
                if (writer != 1 or not epoch or not sequence or not hwnd or outcome != "S" or not chain
                        or token or batch or int(fields[6]) or role != "B" or raw > 2 or source == -2):
                    raise ValueError("invalid NPM1 direct writer receipt")
                direct_source = (epoch, sequence)
            evidence.append("B" if writer == 1 else "G")
        elif any((epoch, sequence, writer_phase, backend)):
            raise ValueError("NPM1 writer data without role")
    if not evidence or (raw > 1 and not raw_role) or any(r != role for r in evidence):
        role = "U"
    # Keep genuinely unmarked receipts separate from a raw/SDK/writer
    # disagreement that the aggregate role classifier also maps to U.
    unmarked = fields[5] == "U" and raw <= 1 and not token and not batch
    direct = direct_source is not None or (not writer and size <= 1 and (not batch or token == batch)
                                           and (role == "B" or unmarked))
    return Receipt(stamp, os_stamp, hardware, role, (source, layer), token, phase, size, present, direct, direct_source)


def read_wire(path):
    packets = []
    pid = hz = None
    ready = ended = False
    reason = None
    with Path(path).open(encoding="utf-8-sig") as stream:
        for line in stream:
            fields = line.split()
            if not fields:
                continue
            if fields[0] != "NPM1" or len(fields) < 2 or ended:
                raise ValueError("unexpected NPM1 record")
            kind = fields[1]
            if kind == "HELLO" and len(fields) == 4 and pid is None:
                hz, pid = map(int, fields[2:])
                if not _positive(hz) or not _positive(pid):
                    raise ValueError("invalid NPM1 clock or PID")
            elif kind == "STATUS" and len(fields) == 4:
                status = fields[2]
                if status == "ready" and pid and int(fields[3]) == 0:
                    ready = True
                elif status == "ended" and int(fields[3]) == 0:
                    ended = True
                elif status in ("lost", "denied", "failed", "ended"):
                    reason = f"collector_{status}_{int(fields[3])}"
                else:
                    raise ValueError("invalid NPM1 status")
            elif kind == "TIMING" and len(fields) == 8 and ready:
                if min(map(int, fields[2:])) < 0:
                    raise ValueError("invalid NPM1 transport timing")
            elif kind == "P" and ready and len(fields) in (8, 11):
                chain, start, outcome = int(fields[2]), int(fields[3]), fields[4]
                count, hwnd = int(fields[5]), int(fields[6])
                if (not 0 <= count <= 256 or not _positive(start) or min(chain, hwnd, int(fields[7])) < 0
                        or outcome not in ("S", "D", "U")):
                    raise ValueError("invalid NPM1 Present")
                token = 0
                if len(fields) == 11:
                    token, simulation, tagged_input = map(int, fields[8:])
                    if not _positive(token) or not 0 < simulation <= start or not 0 <= tagged_input <= start:
                        raise ValueError("invalid NPM1 timing tuple")
                displays = [_receipt(next(stream, "").split(), chain, start, count, token, hwnd, outcome) for _ in range(count)]
                packets.append(Packet(chain, start, outcome, hwnd, displays))
            else:
                raise ValueError("unexpected NPM1 record or collector state")
    if not reason and not (ready and ended):
        reason = "incomplete_collector"
    return dict(pid=pid, hz=hz, packets=packets, reason=reason)


def _output_intervals(session, segments, complete):
    if (not all(_positive(session.get(k)) for k in ("source_window", "output_window"))
            or session["source_window"] == session["output_window"]):
        return [], "missing_window_identity"
    if not complete:
        return [], "incomplete_diagnostics"
    if not segments:
        return [], "no_active_frames"
    if any(not _positive(f.get("display_epoch")) for part in segments for f in part):
        return [], "missing_display_epoch"
    if any(type(f.get("present_result")) is not int for part in segments for f in part):
        return [], "missing_present_result"
    if any(a[-1]["presented_qpc"] >= b[0]["submitted_qpc"] for a, b in zip(segments, segments[1:])):
        return [], "overlapping_display_epochs"
    return [dict(display_epoch=p[0]["display_epoch"], first_submit_qpc=p[0]["submitted_qpc"],
                 last_present_return_qpc=p[-1]["presented_qpc"]) for p in segments], None


def _cohort(runs, hz):
    # Filtering a role can leave sparse observations. Keep the same epoch and
    # unresolved-Present boundaries, and never sort or interpolate timestamps.
    stamps = [[d.stamp for d, _ in run] for run in runs]
    issues = Counter("ties" if a == b else "inversions" for seq in stamps for a, b in zip(seq, seq[1:]) if b <= a)
    delays = [(d.stamp - start) * 1000 / hz for run in runs for d, start in run]
    return dict(receipts=len(delays), order_issues=dict(issues), event_cadence=_cadence(stamps, hz),
                present_to_endpoint=_distribution(delays))


def _hardware_rate(runs, hz, order_issues):
    # The hardware clock is checked on every H, including R. Non-repeated
    # scans may skip native IDs (e.g. mixed H/O), but never reuse them.
    if order_issues:
        return dict(fps=None, intervals=None, reason="nonmonotonic_hardware_clock")
    intervals = ticks = 0
    for run in runs:
        previous = None
        for d, _ in run:
            if d.role == "R":
                continue
            if d.present_id <= 0 or (previous and d.present_id <= previous.present_id):
                return dict(fps=None, intervals=None, reason="invalid_hardware_present_id")
            if previous:
                ticks += d.stamp - previous.stamp
                intervals += 1
            previous = d
    return dict(fps=hz * intervals / ticks if intervals else None, intervals=intervals,
                reason=None if intervals else "no_hardware_interval")


def _domains(selected, hz):
    result = {}
    for name, hardware in (("hardware", True), ("os_only", False)):
        # An H row can carry an additional OS timestamp. It is still one
        # receipt and must not enter both cohorts.
        runs = [[(d, start) for d, start in run if d.hardware == hardware] for _, _, run in selected]
        domain = _cohort(runs, hz)
        if hardware:
            domain["nonrepeat"] = _hardware_rate(runs, hz, domain["order_issues"])
        by_role = {}
        for role, key in (("B", "base"), ("G", "generated"), ("R", "repeated"), ("U", "unknown")):
            by_role[key] = _cohort([[(d, start) for d, start in run if d.role == role] for run in runs], hz)
        result[name] = dict(domain, by_role=by_role)
    return result


def _common_clock(selected, hardware, hz):
    # A mixed sample can use one OS timestamp per receipt, never the primary
    # H and O timestamps interleaved. Keep failed checks separate from counts.
    content, bases = [], []
    issues, reversed_pairs = Counter(), Counter()
    max_reversal = 0
    for _, end, run in selected:
        content.append([])
        bases.append([])
        previous = None
        for d, start in run:
            t = d.stamp if hardware else d.os_stamp
            if not start <= t <= end:
                issues["missing" if not t else "before_present" if t < start else "after_window"] += 1
                previous = None
                continue
            label = ("H" if d.hardware else "O") + d.role
            if previous and t <= previous[0]:
                issues["ties" if t == previous[0] else "inversions"] += 1
                if t < previous[0]:
                    reversed_pairs[previous[1] + "->" + label] += 1
                    max_reversal = max(max_reversal, previous[0] - t)
            previous = t, label
            if d.role != "R":
                content[-1].append(t)
            if d.role == "B":
                bases[-1].append(t)
    check = dict(basis="hardware" if hardware else "os", issues=dict(issues), reversed_pairs=dict(reversed_pairs),
                 max_reversal_ms=max_reversal * 1000 / hz if max_reversal else None)
    return check, content, bases


def _direct_pairs(frames, packets, hwnd, end):
    """Match in both directions. Asynchronous presenters can land inside an
    unrelated call by chance, even when every receipt is unmarked."""
    starts = [f["submitted_qpc"] for f in frames]
    pairs = []
    last_index = -1
    last_scan = 0
    ids = set()
    for packet in packets:
        i = bisect_right(starts, packet.start) - 1
        if (packet.hwnd != hwnd or i <= last_index or packet.start > frames[i]["presented_qpc"]
                or (i > 0 and frames[i-1]["presented_qpc"] >= packet.start)):
            return []
        last_index = i
        if len(packet.displays) > 1:
            return []
        if not packet.displays:
            continue
        receipt, = packet.displays
        if receipt.role == "R":
            continue
        if not receipt.direct or (receipt.direct_source is not None
                                  and receipt.direct_source != (frames[i]["display_epoch"], frames[i]["sequence"])):
            return []
        if packet.outcome != "S" or not receipt.hardware:
            continue
        identity = receipt.plane, receipt.present_id
        if receipt.present_id <= 0 or identity in ids or receipt.stamp <= last_scan:
            return []
        last_scan = receipt.stamp
        ids.add(identity)
        if packet.start <= receipt.stamp <= end:
            pairs.append((receipt.role, receipt.stamp - frames[i]["source_qpc"]))
    return pairs


def _display(session, intervals, wires, chain, reason, segments, conflicts):
    missing = dict(available=False, receipts_available=False, pcl_ms=None)
    if not wires or reason:
        return dict(missing, reason=reason if wires else "no_collector")
    matching = [w for w in wires if w["pid"] == session["processor_pid"] and w["hz"] == session["frequency"]]
    if not matching:
        return dict(missing, reason="no_matching_pid_and_clock")
    # Require both submission and display to lie inside a known visible
    # interval. This trims uncertain leading/trailing frames at every edit.
    bounds = [(p["first_submit_qpc"], p["last_present_return_qpc"]) for p in intervals]
    overlapping = [w for w in matching if any(bounds[0][0] <= p.start <= bounds[-1][1] for p in w["packets"])]
    if len(overlapping) != 1:
        reason = "overlapping_collectors" if overlapping else (matching[0]["reason"] or "no_time_overlap")
        return dict(missing, reason=reason)
    wire, = overlapping
    if wire["reason"]:
        return dict(missing, reason=wire["reason"])
    hwnd = session["output_window"]
    starts = [begin for begin, _ in bounds]
    epochs = defaultdict(list)
    for packet in wire["packets"]:
        index = bisect_right(starts, packet.start) - 1
        if index >= 0 and packet.start <= bounds[index][1]:
            epochs[index].append(packet)
    selected = []
    pairs = []
    outcomes = Counter()
    breaks = 0
    for index, rows in epochs.items():
        end = bounds[index][1]
        candidates = {p.chain for p in rows if p.chain and p.hwnd == hwnd and p.outcome == "S" and p.displays}
        if chain is not None:
            candidates &= {chain}
        if len(candidates) > 1:
            return dict(missing, reason="ambiguous_output_chain")
        if not candidates:
            continue
        native, = candidates
        packets = [p for p in rows if p.chain == native]
        if any(p.hwnd not in (0, hwnd) for p in packets):
            return dict(missing, reason="chain_window_conflict")
        if any(b.start <= a.start for a, b in zip(packets, packets[1:])):
            return dict(missing, reason="nonmonotonic_present")
        # A discarded Present with no receipt is a real gap between displayed
        # images. An unresolved outcome, or a shown packet missing receipts,
        # cannot establish a frame interval across that boundary.
        runs = [[]]
        planes = set()
        direct_frames = None
        outcomes.update(p.outcome for p in packets)
        for packet in packets:
            if packet.outcome != "S" or not packet.displays:
                if packet.outcome != "D" or packet.displays:
                    breaks += 1
                    runs.append([])
                continue
            for d in packet.displays:
                if d.stamp > end:
                    continue
                if d.stamp < packet.start:
                    return dict(missing, reason="inverted_display_receipt")
                if d.plane != (-1, -1):
                    planes.add(d.plane)
                if d.direct_source is not None:
                    if direct_frames is None:
                        direct_frames = {(f["display_epoch"], f["sequence"]): f for f in segments[index]}
                    frame = direct_frames.get(d.direct_source)
                    if not frame or not frame["submitted_qpc"] <= packet.start <= frame["presented_qpc"]:
                        # A physical scan remains real even when this log
                        # cannot confirm the source claimed by the writer.
                        d = d._replace(role="U", direct=False)
                runs[-1].append((d, packet.start))
        if (-2, -2) in planes or len(planes) > 1:
            return dict(missing, reason="ambiguous_display_plane")
        selected.extend((native, end, run) for run in runs if run)
        # Even an explicitly selected chain is insufficient for attribution
        # when another presenter targets this HWND in the same interval.
        if (segments[index][0]["source_qpc"] >= session["session_qpc"]
                and not any(p.hwnd == hwnd and p.chain != native for p in rows)
                and not any(a <= end and b >= bounds[index][0] for a, b in conflicts)):
            pairs.extend(_direct_pairs(segments[index], packets, hwnd, end))
    if not selected:
        return dict(missing, reason="no_matching_display")
    if len({item[0] for item in selected}) > 1:
        return dict(missing, reason="multiple_output_chains")
    hz = session["frequency"]
    domains = _domains(selected, hz)
    hardware = domains["hardware"]
    check, content, bases = _common_clock(selected, not domains["os_only"]["receipts"], hz)
    roles, groups, group_clocks = Counter(), Counter(), Counter()
    # SDK phase order comes from the original receipts. A complete group on
    # the wire does not establish a whole refresh for an OS-only phase.
    for _, _, run in selected:
        expected = None
        clocks = []
        for d, _ in run:
            roles[d.role] += 1
            if d.token and d.phase == 1:
                expected = (d.token, 1, d.count)
                clocks.clear()
            if d.role not in ("G", "B") or expected != (d.token, d.phase, d.count):
                expected = None
                continue
            clocks.append("H" if d.hardware else "O")
            if d.phase == d.count:
                groups[d.count] += 1
                group_clocks["".join(clocks)] += 1
                expected = None
            else:
                expected = (d.token, d.phase + 1, d.count)
    result = dict(receipts_available=True, chain=selected[0][0], clock_domains=domains, clock_check=check,
                  hardware_displays=hardware["receipts"], hardware_fps=hardware["nonrepeat"]["fps"],
                  hardware_intervals=hardware["nonrepeat"]["intervals"],
                  **{"hardware_" + role: info["receipts"] for role, info in hardware["by_role"].items()},
                  displayed=sum(roles.values()), base=roles["B"], generated=roles["G"],
                  repeated=roles["R"], unknown=roles["U"], discarded=outcomes["D"], unresolved=outcomes["U"],
                  complete_sdk_groups=dict(groups), complete_sdk_group_clocks=dict(group_clocks),
                  coverage_breaks=breaks, pcl_ms=None)
    if pairs:
        counts = Counter(role for role, _ in pairs)
        result["source_to_hardware"] = dict(_distribution([ticks * 1000 / hz for _, ticks in pairs]),
                                            base=counts["B"], unknown=counts["U"])
    if check["issues"]:
        return dict(result, available=False, reason="missing_or_inverted_display_clock",
                    basis=None, cadence=None, displayed_base_fps=None)
    return dict(result, available=True, basis=check["basis"], cadence=_cadence(content, hz),
                displayed_base_fps=_cadence(bases, hz)["fps"] if not roles["U"] and not breaks else None)


def _acquire_wait(segments, complete, scale):
    """CPU observations only. None of these intervals measures GPU execution."""
    fields = ("source_fence_pending_qpc", "source_fence_ready_qpc", "pacing_ready_qpc", "copy_reusable_qpc")
    if not any(name in frame for part in segments for frame in part for name in fields):
        return None
    classification = dict(output=0, source_gpu=0, unknown=0)
    unknown, latest = Counter(), Counter()
    samples = {key: [] for key in ("post_to_gate", "gate_to_acquire", "source_ready_lower_bound",
                                   "source_ready_upper_bound", "source_ready_bracket",
                                   "output_after_source_min", "source_after_gate_min")}
    for part in segments:
        for i, frame in enumerate(part):
            post, acquired = frame["source_submitted_qpc"], frame["acquired_qpc"]
            if not all(key in frame for key in fields):
                unknown["not_recorded"] += 1
                continue
            pending, ready, pacing, reusable = (frame[k] for k in fields)
            if (any(t is not None and (not _positive(t) or t > acquired) for t in (pending, ready, pacing, reusable))
                    or any(t is not None and t < post for t in (pending, ready))
                    or (pending and ready and pending > ready)):
                unknown["invalid_observation"] += 1
                continue

            # Pending is the start of a CPU query that still saw an unsignalled
            # fence. Ready is the end of an independent successful query. The
            # acquisition stamp is never substituted for a missing upper bound.
            if pending:
                samples["source_ready_lower_bound"].append(pending - post)
            if ready:
                samples["source_ready_upper_bound"].append(ready - post)
            if pending and ready:
                samples["source_ready_bracket"].append(ready - pending)
            if (not complete or not i or not _positive(frame.get("display_epoch"))
                    or frame.get("present_result") != 0 or part[i-1].get("present_result") != 0):
                unknown["missing_history"] += 1
                continue

            gates = dict(post=post, previous_present_return=part[i-1]["presented_qpc"])
            if pacing:
                gates["pacing_ready"] = pacing
            if reusable:
                gates["copy_reusable"] = reusable
            gate = max(gates.values())
            last = [k for k, t in gates.items() if t == gate]
            latest[last[0] if len(last) == 1 else "tie"] += 1
            samples["post_to_gate"].append(gate - post)
            samples["gate_to_acquire"].append(acquired - gate)
            # Count only strict separation from the last output prerequisite.
            # The separation is a lower bound on the lead, not a stall cost.
            if ready and post < ready < gate:
                classification["output"] += 1
                samples["output_after_source_min"].append(gate - ready)
            elif pending and pending > gate:
                classification["source_gpu"] += 1
                samples["source_after_gate_min"].append(pending - gate)
            else:
                unknown["overlap" if pending or ready else "no_fence_observation"] += 1

    classification["unknown"] = sum(unknown.values())
    return dict(classification=classification, unknown_reasons=dict(unknown), latest_gate=dict(latest),
                **{key: _distribution([t * scale for t in values]) for key, values in samples.items()})


def _client_size(segments):
    """Observed client target on successful visible frames, never a backbuffer extent."""
    counts = Counter()
    changes = comparisons = missing = 0
    for part in segments:
        previous = None
        for frame in part:
            size = frame.get("client_width"), frame.get("client_height")
            if (not all(type(v) is int and 0 < v < 2**31 for v in size)
                    or not _positive(frame.get("display_epoch")) or type(frame.get("present_result")) is not int):
                missing += 1
                previous = None
                continue
            counts[size] += 1
            if previous is not None:
                comparisons += 1
                changes += previous != size
            previous = size
    return dict(available=bool(counts), samples=sum(counts.values()), missing=missing,
                comparisons=comparisons, changes=changes if comparisons else None,
                sizes=[dict(width=w, height=h, frames=n) for (w, h), n in counts.items()])


def _session(header, frames, samples, wires, start, end, chain, conflicts, rebuilt=False):
    hz = header["frequency"]
    excluded = Counter()
    segments = []
    previous = None
    for frame in sorted(frames, key=lambda f: f.get("acquired_qpc") or 0):
        times = [frame.get(key) for key in TIMES]
        reason = None
        if (not all(map(_positive, times)) or not _positive(frame.get("sequence"))
                or not _positive(frame.get("ready_value")) or times != sorted(times)):
            reason = "invalid_or_incomplete"
        elif times[0] < start or times[-1] >= end:
            reason = "outside_window"
        elif frame.get("redraw") is not False:
            reason = "redraw_or_unknown"
        elif frame.get("editing") is not False:
            reason = "editing_or_unknown"
        elif frame.get("visible") is not True:
            reason = "hidden_or_unknown"
        elif frame.get("present_result", 0) != 0:
            reason = "present_not_ok"
        elif previous and (frame["sequence"] <= previous["sequence"] or times[0] <= previous["source_qpc"]
                           or times[2] < previous["presented_qpc"]):
            reason = "nonmonotonic"
        if reason:
            excluded[reason] += 1
            if _positive(times[3]) and _positive(times[4]):
                conflicts.append((times[3], times[4]))
            previous = None
            continue
        if not previous or previous.get("display_epoch") != frame.get("display_epoch"):
            segments.append([])
        segments[-1].append(frame)
        previous = frame

    scale = 1000 / hz
    active = [f for part in segments for f in part]
    # The producer may retain one observed input stamp over hundreds of
    # frames. Only its first observed frame in this interval is a sample.
    inputs = []
    for part in segments:
        after = max(start, header["session_qpc"], part[0]["source_qpc"]) - 1
        for frame in part:
            stamp = frame.get("input_qpc")
            if _positive(stamp) and after < stamp <= frame["source_qpc"]:
                inputs.append(frame)
            after = frame["source_qpc"]

    def elapsed(a, b, rows=active):
        return _distribution([(f[b] - f[a]) * scale for f in rows])

    # Includes GPU readiness and any receiver pacing before the mailbox is
    # acquired. This is not a measurement of kernel IPC execution cost.
    timings = dict(source_capture_to_post=elapsed("source_qpc", "source_submitted_qpc"),
                   post_to_acquire=elapsed("source_submitted_qpc", "acquired_qpc"),
                   acquire_to_copy_submit=elapsed("acquired_qpc", "submitted_qpc"),
                   present_call=elapsed("submitted_qpc", "presented_qpc"),
                   source_to_present_return=elapsed("source_qpc", "presented_qpc"),
                   gpu_copy=_distribution([f["gpu_copy_us"] / 1000 for f in active
                                           if type(f.get("gpu_copy_us")) in (float, int)
                                           and isfinite(f["gpu_copy_us"]) and f["gpu_copy_us"] >= 0]),
                   input_observed_to_capture=elapsed("input_qpc", "source_qpc", inputs),
                   input_observed_to_present_return=elapsed("input_qpc", "presented_qpc", inputs))
    last = samples[-1] if samples else {}
    complete = (last.get("final") is True and last.get("records_written") == len(frames)
                and last.get("records_dropped") == 0 and not excluded["invalid_or_incomplete"]
                and not excluded["nonmonotonic"])
    wait = _acquire_wait(segments, complete, scale)
    if wait is not None:
        timings["acquire_wait"] = wait
    retained = _cadence([[f["source_qpc"] for f in p] for p in segments], hz)
    advances = sum(p[-1]["sequence"] - p[0]["sequence"] for p in segments)
    ticks = sum(p[-1]["source_qpc"] - p[0]["source_qpc"] for p in segments)
    intervals, reason = _output_intervals(header, segments, complete)
    if rebuilt:
        # A replacement swapchain can reuse the previous native address.
        reason = "output_rebuilt"
    if wires and intervals:
        sequences = Counter(f["sequence"] for f in active)
        conflicts.extend((f["submitted_qpc"], f["presented_qpc"]) for f in active if sequences[f["sequence"]] > 1)
    return dict(session=header, diagnostics_complete=complete, records=len(frames), active_frames=len(active),
                excluded=dict(excluded), active_segments=len(segments), retained_sources=retained,
                source_callback_fps=hz * advances / ticks if ticks else None,
                skipped_source_sequences=advances - retained["intervals"], timings=timings,
                resources=_resources(samples, start, end), output_intervals=intervals, client_size=_client_size(segments),
                display=_display(header, intervals, wires, chain, reason, segments, conflicts))


def reduce_bridge(diagnostics, wires=(), *, source_pid=None, processor_pid=None, generation=None,
                  session_qpc=None, start_qpc=None, end_qpc=None, chain=None):
    filters = (source_pid, processor_pid, generation, session_qpc)
    start = 0 if start_qpc is None else start_qpc
    end = 2**64 if end_qpc is None else end_qpc
    if not 0 <= start < end <= 2**64 or any(x is not None and not _positive(x) for x in (*filters, chain)):
        raise ValueError("invalid QPC interval, identity or chain")
    sessions = {}
    rebuilt = set()
    boundaries = defaultdict(list)
    # A duplicate processor lifetime can be present even when the caller
    # filters to one generation. Never allocate its calls to another session.
    windows, spans = {}, {}
    with Path(diagnostics).open(encoding="utf-8-sig") as stream:
        for number, line in enumerate(stream, 1):
            if not line.strip():
                continue
            row = json.loads(line)
            if not isinstance(row, dict) or row.get("schema") != 1:
                raise ValueError(f"unsupported bridge schema at row {number}")
            key = tuple(row.get(k) for k in IDENTITY)
            if not all(map(_positive, key)) or key[0] == key[1]:
                raise ValueError(f"invalid bridge identity at row {number}")
            if row.get("type") == "session":
                windows[key] = row.get("output_window")
            elif row.get("type") == "frame":
                lo, hi = row.get("submitted_qpc"), row.get("presented_qpc")
                if _positive(lo) and _positive(hi):
                    first, last = spans.get(key, (lo, hi))
                    spans[key] = min(first, lo), max(last, hi)
            if any(expected is not None and value != expected for value, expected in zip(key, filters)):
                continue
            kind = row.get("type")
            if kind == "session":
                if key in sessions or not _positive(row.get("frequency")):
                    raise ValueError(f"duplicate session or missing QPC frequency at row {number}")
                sessions[key] = (row, [], [])
                continue
            if key not in sessions:
                raise ValueError(f"no matching session at row {number}")
            header, frames, samples = sessions[key]
            if samples and samples[-1].get("final"):
                raise ValueError(f"row after final diagnostic sample at row {number}")
            if kind == "frame":
                frames.append(row)
            elif kind == "output":
                validate_output(header, row)
                prior = boundaries[key]
                validate_output_step(prior[-1] if prior else None, row)
                prior.append(row)
                if start <= row["qpc"] < end:
                    rebuilt.add(key)
            elif kind == "memory" and _positive(row.get("qpc")) and _positive(row.get("end_qpc")):
                samples.append(row)
            else:
                raise ValueError(f"invalid diagnostic row {number}")
    wire_data = [read_wire(path) for path in wires]
    result = []
    for key, (header, frames, samples) in sessions.items():
        conflicts = [span for other, span in spans.items() if other != key and other[1] == key[1]
                     and windows.get(other) == windows.get(key)]
        edges = boundaries[key]
        if edges and edges[-1].get("phase") in ("source", "created"):
            raise ValueError("Incomplete Carrier output handoff")
        transitions = [validate_handoff(edges[i - 2:i + 1], frames) for i, edge in enumerate(edges)
                       if edge.get("phase") == "visible" and edge["qpc"] >= start and edges[i - 2]["qpc"] < end]
        summary = _session(header, frames, samples, wire_data, start, end, chain, conflicts, key in rebuilt or bool(transitions))
        # Older captures have a single atomic output edge. Do not synthesize
        # hidden warmup or a three-phase handoff for those records.
        atomic = [{k: edge[k] for k in ("qpc", "sequence", "display_epoch", "flags")}
                  for edge in edges if "phase" not in edge and start <= edge["qpc"] < end]
        if atomic:
            summary.update(steady_state=False, atomic_rebinds=atomic)
        if transitions:
            summary.update(steady_state=False, output_handoffs=transitions)
        result.append(summary)
    return dict(schema="nr-nexus-bridge-metrics/1", start_qpc=start_qpc, end_qpc=end_qpc, sessions=result)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("diagnostics", type=Path)
    parser.add_argument("--wire", type=Path, action="append", default=[], dest="wires",
                        help="original NPM1 file, repeat for different processor PIDs")
    for key in ("source-pid", "processor-pid", "generation", "session-qpc", "chain"):
        parser.add_argument("--" + key, type=lambda value: int(value, 0))
    parser.add_argument("--start-qpc", type=int, help="inclusive lower bound")
    parser.add_argument("--end-qpc", type=int, help="exclusive upper bound")
    parser.add_argument("--output", type=Path, help="new JSON summary file (default stdout)")
    args = vars(parser.parse_args())
    output = args.pop("output")
    try:
        report = reduce_bridge(**args)
        if not report["sessions"]:
            raise ValueError("no matching bridge sessions")
        summary = json.dumps(report, indent=2, allow_nan=False)
        if output:
            with output.open("x", encoding="utf-8") as stream:
                stream.write(summary + "\n")
        else:
            print(summary)
    except (OSError, TypeError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
