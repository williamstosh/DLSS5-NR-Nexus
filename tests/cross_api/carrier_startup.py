"""One DEV ETW session, armed as soon as the synthetic source owns a Carrier.

The two timelines use the same QPC. Hidden Carrier returns are not displays.
No replay, process discovery, or second collector is needed to fill a gap.
"""

from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
from pathlib import Path
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/game-test"))
import bridge_metrics as metrics
import carrier_capture as trace
import foreground
from receipt_json import write_json


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


class ColdFeed(trace.Feed):
    """Reuse the append-only reader but keep the first, pre-session source image."""
    def add(self, row):
        if row.get("schema") != 1 or row.get("source_pid") != self.source_pid:
            raise ValueError("Unexpected diagnostic record")
        if row["type"] == "session":
            if (self.session or row["api"] != 0xb000 or row["source_bits"] != 32 or row["laa"] is not False
                    or row["generation"] != 1 or row["frequency"] != self.hz
                    or not all(trace.positive(row[k]) for k in (*metrics.IDENTITY, "source_window", "output_window"))
                    or row["source_pid"] == row["processor_pid"]
                    or row["source_window"] == row["output_window"]):
                raise ValueError("Expected one initial non-LAA x86 DX11 session")
            self.session = row
            return
        if not self.session or any(row.get(k) != self.session[k] for k in metrics.IDENTITY):
            raise ValueError("Session identity changed")
        if row["type"] == "frame":
            times = [row[k] for k in metrics.TIMES]
            if (not all(map(trace.positive, times)) or sorted(times) != times or not trace.positive(row["sequence"])
                    or not trace.positive(row["ready_value"]) or not trace.positive(row["display_epoch"])
                    or any(type(row[k]) is not bool for k in ("visible", "editing", "redraw"))
                    or type(row["present_result"]) is not int):
                raise ValueError("Invalid frame clock or visibility")
            self.frames.append(row)
        elif row["type"] == "output":
            raise ValueError("Output rebind during cold-start measurement")
        elif row["type"] != "memory" or row["records_dropped"]:
            raise ValueError("Unexpected or incomplete diagnostics")


def counts(packets, end):
    # U at Present level means unresolved. Role U at scan level is a
    # different fact (the display occurred, but the writer is unknown).
    outcomes = Counter(p.outcome for p in packets)
    displays = [d for p in packets if p.outcome == "S" for d in p.displays if d.stamp < end]
    hardware = sum(d.hardware for d in displays)
    return dict(H=hardware, O=len(displays)-hardware, U=outcomes["U"], D=outcomes["D"],
                outcomes=dict(outcomes), roles=dict(Counter(d.role for d in displays)))


def inspect_wire(wire, pid, hwnd, hz, begin, end, edge):
    if wire["reason"] or (wire["pid"], wire["hz"]) != (pid, hz):
        raise ValueError(wire["reason"] or "Collector identity or clock differs")
    packets = [p for p in wire["packets"] if begin <= p.start < end]
    target = [p for p in packets if p.hwnd == hwnd and p.chain]
    displays = [(p, d) for p in target if p.outcome == "S" for d in p.displays if d.stamp < end]
    if any(d.stamp < p.start for p, d in displays):
        raise ValueError("Display predates its submit")
    planes = sorted({d.plane for _, d in displays if d.hardware})
    chains = sorted({p.chain for p in target})
    conflict = any((not p.chain or p.hwnd != hwnd) and
                   (p.chain in chains and p.hwnd or any(d.hardware for d in p.displays)) for p in packets)
    hardware = [(p.start, d.stamp) for p, d in displays if d.hardware]
    reason = ("conflicting_hardware_owner" if conflict else "missing_hardware" if not hardware
              else "ambiguous_chain_or_plane" if len(chains) != 1 or len(planes) != 1
              else "unordered_hardware" if any(a[1] >= b[1] for a, b in zip(hardware, hardware[1:])) else None)
    stages = {}
    if edge:
        stages["before_visible_submit"] = counts([p for p in target if p.start < edge], end)
        stages["from_visible_submit"] = counts([p for p in target if p.start >= edge], end)
    return dict(pid=pid, hwnd=hwnd, chains=chains, planes=planes, packets=len(packets), matching=len(target),
                missing_hwnd=sum(not p.hwnd for p in packets), excluded=len(packets)-len(target),
                raw=counts(packets, end), **counts(target, end), by_submit=stages,
                first_bound_submit_qpc=min((p.start for p in target), default=None), reason=reason), hardware


def cold_metrics(report, rows, source, carrier):
    session = report["session"]
    hz, begin, end = session["frequency"], report["launch_qpc"], report["end_qpc"]
    ready = report["ready_qpc"]
    if not 0 < begin <= ready < end:
        raise ValueError("Invalid observation interval")
    frames = sorted((f for f in rows if f["submitted_qpc"] < end), key=lambda f: f["acquired_qpc"])
    if not frames or any(a["presented_qpc"] > b["acquired_qpc"] or a["display_epoch"] > b["display_epoch"]
                         or (not b["redraw"] and a["sequence"] >= b["sequence"])
                         for a, b in zip(frames, frames[1:])):
        raise ValueError("Missing or stale Carrier frames")

    def shown(f):
        return f["visible"] and not f["editing"] and not f["redraw"] and f["present_result"] == 0

    first = next((f for f in frames if shown(f)), None)
    edge = first["submitted_qpc"] if first else None
    src, src_h = inspect_wire(source, session["source_pid"], session["source_window"], hz, begin, end, edge)
    out, out_h = inspect_wire(carrier, session["processor_pid"], session["output_window"], hz, begin, end, edge)
    hidden = [f for f in frames if not f["visible"]]
    epochs = []
    for f in frames:
        if not epochs or epochs[-1]["display_epoch"] != f["display_epoch"]:
            epochs.append(dict(display_epoch=f["display_epoch"], visible=f["visible"], frames=0,
                               first_submit_qpc=f["submitted_qpc"], first_sequence=f["sequence"]))
        if epochs[-1]["visible"] != f["visible"]:
            raise ValueError("Visibility changed inside an epoch")
        epochs[-1].update(frames=epochs[-1]["frames"] + 1, last_return_qpc=f["presented_qpc"],
                          last_sequence=f["sequence"])
    prior_returns = [f["presented_qpc"] for f in hidden if edge and f["submitted_qpc"] < edge]
    result = dict(source=src, carrier=out, epochs=epochs, hidden_frames=len(hidden), total_frames=len(frames),
                  first_submit_qpc=frames[0]["submitted_qpc"], first_visible_submit_qpc=edge,
                  last_hidden_return_qpc=max(prior_returns, default=None),
                  ready_by_first_submit=ready <= frames[0]["submitted_qpc"],
                  ready_by_first_visible=edge is not None and ready <= edge, gap_available=False,
                  first_hardware_gap_ms=None, maximum_observed_gap_ms=None)
    # The first visible application submit is an attribution boundary, not
    # the OS ShowWindow timestamp. Never promote a hidden submission to H.
    if not prior_returns:
        return dict(result, gap_reason="missing_hidden_to_visible_edge")
    if ready > edge:
        return dict(result, gap_reason="late_collector")
    if src["reason"] or out["reason"]:
        return dict(result, gap_reason="source_" + src["reason"] if src["reason"] else "carrier_" + out["reason"])
    if src["planes"][0][0] != out["planes"][0][0]:
        return dict(result, gap_reason="different_display_sources")
    initial_epoch = next(e for e in epochs if e["display_epoch"] == first["display_epoch"])
    right = next((stamp for start, stamp in out_h if edge <= start <= initial_epoch["last_return_qpc"]
                  and stamp <= initial_epoch["last_return_qpc"]), None)
    if right is None:
        return dict(result, gap_reason="missing_first_visible_carrier_hardware")
    # A previously queued source frame can scan after the first visible
    # Carrier submit. Only actual hardware timestamps delimit the interval.
    stamps = [stamp for _, stamp in src_h if stamp < right]
    if not stamps or stamps[0] >= edge:
        return dict(result, gap_reason="missing_source_hardware_before_visibility")
    if any(stamp >= right for _, stamp in src_h) or any(start < edge for start, _ in out_h):
        return dict(result, gap_reason="overlapping_scan_ownership")
    if any(not f["visible"] for f in frames if f["submitted_qpc"] >= edge):
        return dict(result, gap_reason="visibility_lost")
    return dict(result, gap_available=True, last_source_hardware_qpc=stamps[-1], first_carrier_hardware_qpc=right,
                first_hardware_gap_ms=(right-stamps[-1])*1000/hz,
                maximum_observed_gap_ms=max(b-a for a, b in zip(stamps, stamps[1:]+[right]))*1000/hz)


def verify_inputs(run):
    if (run.parent != ROOT / "tmp/cross-api/pipeline" or not run.name.startswith("carrier-startup-")
            or run.resolve(strict=True) != run):
        raise ValueError("Expected isolated startup fixture")
    plan = read(run / "request.json")
    life = read(run / "artifact-lifecycle.json")
    if (plan["route"] != "carrier_startup" or not plan["dev"] or plan["architecture"] != "x86"
            or plan["stage_only"] or plan["arguments"][:2] != ["--api", "dx11"] or not 3 <= plan["capture_seconds"] <= 60
            or life["status"] != "Running" or life["ownerPid"] != plan["launcher_pid"]
            or not trace.runner.acceptance_owner_is_parent(life["ownerPid"])):
        raise ValueError("Unexpected startup source or owner")
    files = read(run / "inputs.json")
    carrier = run / "NR-Nexus-Carrier/nexus-carrier.exe"
    monitor = carrier.parent / trace.MONITOR
    for image in (run / "source_app.exe", carrier, monitor):
        expected = [i["sha256"] for i in files if i["path"] == image.relative_to(run).as_posix()]
        if image.resolve(strict=True) != image or expected != [trace.runner.sha(image).upper()]:
            raise ValueError("Unexpected startup input")
    if plan.get("external_monitor"):
        monitor, digest = trace.select_monitor(monitor, True)
        if digest != plan["external_monitor"]:
            raise ValueError("Dual monitor override changed")
    return carrier, monitor, plan["capture_seconds"]


def next_process(stack, path, parent):
    raw = json.loads(sys.stdin.readline())
    if raw["parent"] != parent or not trace.positive(raw["pid"]) or not trace.positive(raw["created"]):
        raise ValueError("Unexpected launch binding")
    target = trace.owner(stack, raw["pid"], created=raw["created"], path=path)
    target.update(parent=parent, discovered_qpc=raw["qpc"])
    return target


def observe(run, report):
    carrier, monitor, seconds = verify_inputs(run)
    capture = run / "startup"
    if capture.resolve(strict=True) != capture or any(capture.iterdir()):
        raise ValueError("Expected a fresh capture directory")
    (capture / "work").mkdir()
    report["_owned"] = True
    hz = trace.clock("QueryPerformanceFrequency")
    digest = trace.runner.sha(monitor)
    print("READY", flush=True)
    with ExitStack() as stack, ThreadPoolExecutor(max_workers=1) as workers:
        src = next_process(stack, run / "source_app.exe", read(run / "request.json")["launcher_pid"])
        activation = workers.submit(foreground.activate, run / "source_app.exe", src["pid"], src["created"])
        out = next_process(stack, carrier, src["pid"])
        if out["created"] < src["created"] or src["pid"] == out["pid"]:
            raise ValueError("Unexpected child lifetime")
        source_path = capture / "work" / f"source-{src['pid']}.npm1"
        companion = dict(pid=src["pid"], created=src["created"], path=str(source_path), monitor_sha256=digest)
        feed = ColdFeed(carrier.with_name("NR-Nexus-Bridge.jsonl"), src["pid"], 1, 0, hz)
        report.update(source=src, output=out, monitor_sha256=digest, frequency=hz, launch_qpc=trace.clock())
        with trace.collector(monitor, out, hz, capture, time.monotonic()+8, False, source=companion) as child:
            ready = trace.clock()
            end = ready + seconds*hz
            report.update(ready_qpc=ready, end_qpc=end)
            receipt = activation.result()
            write_json(run / "foreground.json", receipt)
            src["hwnd"] = receipt["hwnd"]
            # Reserve the source settlement interval outside the fixed capture
            # window, including if the last DXGI call was the display handoff.
            while trace.clock() < end + (9*hz+3)//4:
                if child.poll() is not None:
                    raise RuntimeError("Collector stopped early")
                feed.poll()
                if feed.session:
                    session = report["session"] = feed.session
                    if session["processor_pid"] != out["pid"] or session["source_window"] != src["hwnd"]:
                        raise RuntimeError("Startup session differs from owned targets")
                    out["hwnd"] = session["output_window"]
                    visible = trace.window_state(src, out)
                    if visible and "visible_poll_qpc" not in report:
                        report["visible_poll_qpc"] = trace.clock()
                elif (not trace.desktop.window_alive(src) or trace.desktop.u.GetForegroundWindow() != src["hwnd"]
                      or not trace.desktop.same_process(out)):
                    raise RuntimeError("Source or Carrier changed before binding")
                time.sleep(.025)
            feed.poll()
            if not feed.session or "hwnd" not in out:
                raise RuntimeError("Missing Carrier session")
            trace.window_state(src, out)
        output_path = capture / "presentmon.npm1"
        report["wire_sha256"] = dict(source=trace.runner.sha(source_path), carrier=trace.runner.sha(output_path))
        report["measurement"] = cold_metrics(report, feed.frames, metrics.read_wire(source_path),
                                             metrics.read_wire(output_path))
        report["verified"] = True


if __name__ == "__main__":
    directory = Path(sys.argv[1])
    result = dict(verified=False)
    try:
        observe(directory, result)
    except Exception as exc:
        result["error"] = str(exc)
        raise
    finally:
        if result.pop("_owned", False):
            write_json(directory / "startup/capture.json", result)
