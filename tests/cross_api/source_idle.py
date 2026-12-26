# Copyright (C) 2026. SPDX-License-Identifier: MIT
"""Check a finished DX11 DEV pipeline run with --idle-probe and foreground verification.

The source pumps messages while pausing Draw/Present. Its IsWindowVisible
samples describe the bound Carrier HWND, not physical refresh or pixel data.
The two pauses are deliberately part of the source CSV, never a benchmark.
"""
import argparse
import csv
import json
from itertools import groupby
from pathlib import Path


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def records(path):
    with path.open(encoding="utf-8-sig") as stream:
        return [json.loads(line) for line in stream]


def analyze(run):
    lifecycle = read(run / "artifact-lifecycle.json")
    request = read(run / "request.json")
    require(lifecycle["status"] == "Passed" and lifecycle["fixtureExecutable"] == "source_app.exe"
            and request["dev"] is True and request["arguments"].count("--idle-probe") == 1
            and "--abrupt-at" not in request["arguments"], "expected a completed idle pipeline")
    events = records(run / "source.stdout.log")
    start, finish = events[0], events[-1]
    require(start["event"] == "started" and start["idle_probe"] is True and start["api"] == "dx11"
            and finish["event"] == "finished" and not finish["quit"] and not finish["occluded"],
            "missing successful DX11 fixture receipts")
    bound, = (row for row in events if row["event"] == "idle_bound")
    front = read(run / "foreground.json")
    hz = start["qpc_frequency"]
    require(front["pid"] == start["pid"] and front["hwnd"] == start["hwnd"] and hz > 0
            and 0 < front["created"] == bound["source_created"] <= bound["processor_created"],
            "foreground process or window changed")
    with (run / "source.csv").open(encoding="utf-8-sig", newline="") as stream:
        source = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(stream)]
    require(len(source) == finish["frames"] and all(
        r["frame"] == i and r["status"] == 0 and r["begin_qpc"] <= r["present_qpc"] <= r["return_qpc"]
        and (not i or r["begin_qpc"] >= source[i - 1]["return_qpc"]) for i, r in enumerate(source)),
        "missing, occluded or unordered source frames")
    samples = [e for e in events if e["event"] == "idle_sample"]
    require([k for k, _ in groupby(s["phase"] for s in samples)] == list(range(6)),
            "incomplete pause/resume schedule")
    for i, s in enumerate(samples):
        frame = s["frame"]
        require(s["foreground"] == 1 and s["deactivated"] == samples[0]["deactivated"] and s["visible"] in (0, 1)
                and 0 < frame <= len(source) and source[frame - 1]["return_qpc"] == s["previous_return_qpc"] <= s["qpc"]
                and (frame == len(source) or s["qpc"] <= source[frame]["begin_qpc"])
                and (not i or s["qpc"] > samples[i - 1]["qpc"]), "idle sample lacks foreground or CSV binding")
    data = records(run / "NR-Nexus-Carrier" / "NR-Nexus-Bridge.jsonl")
    session, = (r for r in data if r["type"] == "session")
    keys = ("processor_pid", "session_qpc", "generation")
    require(session["source_pid"] == start["pid"] and session["source_window"] == start["hwnd"]
            and session["source_bits"] == start["bits"] and session["frequency"] == hz and session["api"] == 0xb000
            and all(bound[k] == session[k] for k in (*keys, "output_window"))
            and all(r["type"] in ("session", "memory", "frame") and all(
                r[k] == session[k] for k in (*keys, "source_pid")) for r in data),
            "unexpected output change or session mismatch")
    frames = sorted((r for r in data if r["type"] == "frame"), key=lambda r: r["acquired_qpc"])
    final = data[-1]
    require(final["type"] == "memory" and final["final"] and not final["error"]
            and len(frames) == final["records_written"] and not final["records_dropped"],
            "incomplete Carrier record")
    for i, r in enumerate(frames):
        require(r["present_result"] == 0 and not r["editing"] and not r["redraw"] and type(r["visible"]) is bool
                and 0 < r["source_qpc"] <= r["source_submitted_qpc"] <= r["acquired_qpc"]
                <= r["submitted_qpc"] <= r["presented_qpc"] and r["display_epoch"] > 0
                and (not i or (frames[i - 1]["sequence"] < r["sequence"]
                               and frames[i - 1]["presented_qpc"] <= r["acquired_qpc"])),
                "failed, duplicate or unordered Carrier Present")

    def ms(ticks):
        return round(ticks * 1000 / hz, 3)

    pauses = []
    for phase, target in ((1, 1600), (3, 3200)):
        paused = [s for s in samples if s["phase"] == phase]
        resumed = [s for s in samples if s["phase"] == phase + 1]
        # The first resumed sample still precedes Draw. No visibility change
        # caused by the new Present can affect this endpoint.
        observed = paused + resumed[:1]
        begin, end = observed[0]["qpc"], observed[-1]["qpc"]
        n = observed[0]["frame"]
        require(n < len(source) and all(s["frame"] == n for s in observed) and observed[0]["visible"],
                "pause has no preceding visible output or contains source frames")
        before, after = source[n - 1], source[n]
        require(not any(before["return_qpc"] < r["source_qpc"] < after["begin_qpc"] for r in frames),
                "Carrier acquired new source content during pause")
        pre = [r for r in frames if begin - 5 * hz // 4 <= r["presented_qpc"] <= begin]
        limit = next(s["qpc"] for s in samples if s["phase"] == phase + 2)
        post = [r for r in frames if r["source_qpc"] >= after["begin_qpc"] and r["presented_qpc"] <= limit]
        active = [r for r in post if r["visible"]]
        require(pre and active, "no Carrier Present before pause or after resume")
        # The last in-flight source frame may finish its Carrier Present
        # after the pause begins. Measure the gap from the real last finish.
        pending = [r for r in frames if r["source_qpc"] <= before["return_qpc"] and r["presented_qpc"] > begin]
        prior = (pending or pre)[-1]
        stable = all(rows[-1]["presented_qpc"] - rows[0]["presented_qpc"] >= hz
                     and all(r["visible"] and r["display_epoch"] == rows[0]["display_epoch"] for r in rows)
                     and all(b["presented_qpc"] - a["presented_qpc"] < hz / 4 for a, b in zip(rows, rows[1:]))
                     for rows in (pre + pending, active))
        poll_gap = max(b["qpc"] - a["qpc"] for a, b in zip(observed, observed[1:]))
        states = [k for k, _ in groupby(s["visible"] for s in observed)]
        hidden = next((s["qpc"] for s in observed if not s["visible"]), None)
        old, new = prior["display_epoch"], active[0]["display_epoch"]
        if phase == 1:
            behavior = states == [1] and old == new and len(post) == len(active) and all(s["visible"] for s in resumed)
        else:
            # GetTickCount64 can round by one timer tick. The Carrier checks
            # for activity at least every 50 ms, independent of our samples.
            behavior = (states == [1, 0]
                        and 1980 * hz <= (hidden - prior["presented_qpc"]) * 1000 <= 2070 * hz + 1000 * poll_gap
                        and not post[0]["visible"]
                        and new == old + 2 and post[0]["display_epoch"] == old + 1)
        pauses.append(dict(
            ok=stable and behavior and target * hz <= (end - begin) * 1000 <= (target + 100) * hz
            and poll_gap <= hz // 10, stable_before_after=stable, expected_visibility=behavior,
            target_ms=target, frame=n, begin_qpc=begin, end_qpc=end, pause_ms=ms(end - begin),
            source_present_gap_ms=ms(after["present_qpc"] - before["present_qpc"]),
            previous_present_qpc=before["present_qpc"], previous_return_qpc=before["return_qpc"],
            resumed_present_qpc=after["present_qpc"],
            resumed_return_qpc=after["return_qpc"], samples=len(observed), max_poll_gap_ms=ms(poll_gap),
            visible_states=states, first_hidden_ms=ms(hidden - begin) if hidden else None,
            hidden_since_last_present_ms=ms(hidden - prior["presented_qpc"]) if hidden else None,
            prior_visible_presents=sum(r["visible"] for r in pre + pending), in_flight=len(pending),
            resumed_visible_presents=len(active), last_carrier_qpc=prior["presented_qpc"],
            resumed_visible_qpc=active[0]["presented_qpc"],
            prior_epoch=old, resumed_epoch=new, first_resumed_epoch=post[0]["display_epoch"],
            resume_to_visible_present_ms=ms(active[0]["presented_qpc"] - end),
            carrier_visible_gap_ms=ms(active[0]["presented_qpc"] - prior["presented_qpc"])))
    # v4 introduced source activity. The later depth negotiations did not
    # change the source, window, or Present evidence used by this check.
    version = session["wire_version"]
    compatible = type(version) is int and version in (4, 5, 6, 7, 8)
    return dict(ok=compatible and all(p["ok"] for p in pauses),
                wire_version=session["wire_version"], evidence="NATIVE_GPU", scope="HWND samples and Present returns",
                source_pid=start["pid"], source_window=start["hwnd"], frequency=hz,
                binding=bound, pauses=pauses)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    args = parser.parse_args()
    try:
        result = analyze(args.run)
    except (OSError, ValueError, KeyError, TypeError, IndexError, StopIteration) as error:
        parser.error(f"Invalid idle evidence: {error}")
    print(json.dumps(result, indent=2))
    raise SystemExit(0 if result["ok"] else 1)
