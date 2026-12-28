"""Score the DX11 CameraPhase fixture's generated frames against held-out rendered bases.

Compare A (reconstructed) and B (NVOF) on even input stamps. C (reconstructed)
and optional D (NVOF) supply odd base stamps. Each reference has its own
NR/SR history. This measures a small moving-edge ROI, not isolated NR or SR
accuracy, physical display color, game content, input latency or throughput.
"""
import argparse
from collections import Counter, defaultdict
import csv
from dataclasses import dataclass
import json
from pathlib import Path
from statistics import mean
import sys

import numpy as np

import bridge_metrics
import carrier_capture
import phase_report
from static_capture import read, sha

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from offline.contracts import compare_raw


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def one(items, label):
    values = list(items)
    require(len(values) == 1, f"{label}: expected one, found {len(values)}")
    return values[0]


def link(group, displays, rows, source):
    """Follow one physical G,B token back through two distinct Present calls."""
    scans = group["screens"]
    require(len(scans) == 2 and scans[0] < scans[1], "not one G/B pair")
    for phase, (tick, role) in enumerate(zip(scans, "GB"), 1):
        d = one(displays.get(tick, ()), "display")
        require(d.hardware and (d.token, d.phase, d.count, d.role) == (group["token"], phase, 2, role),
                "unexpected physical display role or token")
    q = group["qpc"]
    row = one((r for r in rows if r["submitted_qpc"] <= q["ProxyPresentBeginQpc"]
               <= q["ProxyPresentEndQpc"] <= r["presented_qpc"]), "Carrier Present")
    require(row["visible"] and not row["editing"] and not row["redraw"] and row["present_result"] == 0,
            "not a delivered base")
    src = one((x for x in source if x["present_qpc"] <= row["source_qpc"] <= x["return_qpc"]), "source Present")
    require((src["width"], src["height"], src["status"], src["depth_generation"], src["depth_bound"])
            == (960, 540, 0, 1, 1), "unexpected fixture result or depth")
    return row, src


def expected_depth(feed, source_mode, legacy):
    if legacy and not feed:
        require(source_mode in (1, 2), "legacy capture requires an explicit DX11 source depth request")
    return "discovered" if feed or legacy else "plane"


def consumers(events, row, motion, fg_only, depth):
    # Application sequence and epoch are independent of both SDK and Bridge.
    fields = [e["properties"] for e in events if e["name"] == "SceneConsumer"
              and row["submitted_qpc"] <= e["qpc"] <= row["presented_qpc"]
              and e["properties"].get("Consumer") in ("nr", "sr", "fg")]
    readers = carrier_capture.scene_consumers(fields)
    groups = readers["groups"]
    expected = ["fg"] if fg_only else ["fg", "nr", "sr"]
    require(not readers["rejected"] and sorted(g["consumer"] for g in groups) == expected,
            "missing or ambiguous NR/SR/FG receipts")
    keys = ("output", "device", "view", "generation", "epoch")
    identity = one({tuple(g[k] for k in keys) for g in groups}, "output identity")
    sequences = set()
    for g in groups:
        source = one(g["sources"], "consumer guide source")
        require((source["motion"], source["depth"]) == (motion, depth), "unexpected M/D for " + g["consumer"])
        start, end = one(source["sequence_ranges"], "application sequence range")
        require(start == end, "multiple application sequences")
        sequences.add(start)
    return identity, one(sequences, "application sequence"), {g["consumer"]: g["events"] for g in groups}


class Timing:
    def __init__(self, directory):
        self.run = run = directory.resolve(strict=True)
        self.path = path = run / "capture"
        self.capture = capture = read(path / "capture.json")
        self.timing = timing = read(path / "reflex.json")
        session = capture["session"]
        self.hz, self.pid = session["frequency"], session["processor_pid"]
        require(capture["ok"] and read(run / "artifact-lifecycle.json")["status"] == "Passed", "unfinished run")
        geometry = ("api", "source_bits", "width", "height", "output_width", "output_height", "format", "color")
        require(tuple(session[k] for k in geometry) == (0xb000, 32, 960, 540, 960, 540, 87, 0),
                "expected SDR8 DX11 x86 960x540")
        identity = dict(source_pid=session["source_pid"], source_window=session["source_window"],
                        output_pid=self.pid, output_window=session["output_window"],
                        generation=session["generation"], display_epoch=capture["display_epoch"])
        require(timing["qpc_frequency"] == self.hz and timing["identity"] == identity, "Reflex identity mismatch")
        self.displays = defaultdict(list)
        wire = path / "presentmon.npm1"
        require(sha(wire) == capture["presentmon"]["sha256"], "wire SHA mismatch")
        for p in carrier_capture.output_wire(wire, session)["packets"]:
            if p.chain == capture["presentmon"]["chain"] and p.hwnd == session["output_window"] and p.outcome == "S":
                for display in p.displays:
                    self.displays[display.stamp].append(display)
        with (run / "source.csv").open(encoding="utf-8-sig", newline="") as src:
            self.source = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(src)]
        self.rows = []
        self.bridge = run / "NR-Nexus-Carrier/NR-Nexus-Bridge.jsonl"
        with self.bridge.open(encoding="utf-8-sig") as stream:
            for r in map(json.loads, stream):
                if (r["type"] == "frame" and all(r[k] == session[k] for k in bridge_metrics.IDENTITY)
                        and capture["first_sequence"] <= r["sequence"] <= capture["last_sequence"]
                        and r["display_epoch"] == capture["display_epoch"]):
                    self.rows.append(r)

    def verify(self, feed, phase, meta, request):
        capture = self.capture
        settings, args = request["configuration"], request["arguments"].copy()
        require(args[args.index("--camera-phase") + 1] == phase and args[args.index("--fps") + 1] == 60
                and "--depth-scene" in args and "--depth-camera" in args
                and request["dev"] and not request.get("hot_settings") and settings["NRSceneFeed"] == feed,
                "unexpected fixture mode")
        stages = settings.get("NeuralUplift"), settings.get("NRUnifiedDLSSSR")
        require(stages in ((0, 0), (1, 1)) and settings.get("NRVideoSRMode", 0) == 0, "unsupported NR/SR combination")
        for when in ("dev_before", "dev_after"):
            state = capture[when]
            sl = state["fg"]["streamline"]
            requested = state["scene_feed"]["requested"]
            require(state["response"]["state"]["settings"]["NeuralUplift"] == stages[0]
                    and requested["NRUnifiedDLSSSR"] == stages[1] and requested["NRIndependentFG"] == 1
                    and requested["NRSceneFeed"] == feed and sl["installed_model"] == 1
                    and sl["tensor_active"] and sl["sdk_group_multiplier"] == 2, "expected Tensor XeSS-FG 2x")
        batch = capture["phase_sample"]
        require(meta["complete"] and meta["pid"] == self.pid and int(meta["created"]) == int(capture["output"]["created"])
                and meta["hwnd"] == capture["output"]["hwnd"] and meta["settings"] == settings and meta["requested"] == 12
                and capture["start_qpc"] <= meta["start"] < meta["end"] <= meta["read_end"] <= capture["end_qpc"]
                and all(meta[k] == batch[k] for k in ("name", "capture_id", "settings", "start", "end"))
                and sha(self.path / "carrier_phases.json") == batch["receipt_sha256"], "phase capture identity")
        args[args.index("--camera-phase") + 1] = None
        # In the fixed frame-stamped fixture this only controls the shutdown
        # deadline. Capture boundaries and per-frame times are checked below.
        args[args.index("--seconds") + 1] = None
        inputs = {v["path"]: v["sha256"] for v in read(self.run / "inputs.json")}
        adapter = tuple(capture["session"][k] for k in ("luid_high", "luid_low"))
        signature = (inputs, args, dict(settings, NRSceneFeed=None), adapter, self.hz,
                     meta["script_sha256"], meta["capture"]["format"])
        return signature, stages == (0, 0)

    def sample(self, feed, phase, legacy=False):
        path = self.path
        meta, proof = read(path / "carrier_phases.json"), read(path / "phase_events.json")
        request = read(self.run / "request.json")
        signature, fg_only = self.verify(feed, phase, meta, request)
        require(proof["capture_id"] == meta["capture_id"], "wrong phase trace")
        host, screens = defaultdict(list), defaultdict(list)
        for event in proof["events"]:
            require(event["pid"] == self.pid, "foreign process")
            if event["name"] == "StandaloneXeFGStreamline":
                p = event["properties"]
                host[p["Epoch"], p["Sequence"]].append(dict(p, host_qpc=event["qpc"]))
        for group in self.timing["groups"]:
            screens[group["epoch"], group["sequence"]].append(group)
        raw = path / "carrier_phases/planes.raw"
        report, frames = phase_report._inspect(meta, raw, host, screens)
        require(report["format"] in (28, 87) and report["roi"] == [384, 222, 192, 96], "expected SDR8 edge ROI")
        motion = "reconstructed" if feed else "nvof"
        depth = expected_depth(feed, request.get("source_depth_dx11", 0), legacy)
        accepted, rejected, identities = {}, [], set()
        for group in report["groups"]:
            key = group["epoch"], group["sequence"]
            try:
                require(group["exact_group"] and group["model"] == "XeSS-FG" and group["count"] == 1,
                        "unconfirmed SDK/display group")
                screen = one(screens[key], "SDK screen")
                row, src = link(screen, self.displays, self.rows, self.source)
                require(row["submitted_qpc"] <= host[key][0]["host_qpc"] <= row["presented_qpc"],
                        "host event outside Present")
                identity, app, events = consumers(proof["events"], row, motion, fg_only, depth)
                stamp = src["stamp"]
                require(stamp == src["frame"] * 2 + phase, "inconsistent stamp")
            except ValueError as err:
                rejected.append(dict(sdk=key[1], reason=str(err)))
                continue
            require(stamp not in accepted, "ambiguous repeated source stamp")
            identities.add(identity)
            accepted[stamp] = dict(stamp=stamp, frame=src["frame"], bridge=row["sequence"], sdk=key[1], epoch=key[0],
                                   token=screen["token"], first=group["first"], scan=screen["screens"],
                                   app=app, readers=events, source_qpc=row["source_qpc"],
                                   submitted_qpc=row["submitted_qpc"], presented_qpc=row["presented_qpc"])
        require(len(identities) <= 1, "output changed during capture")
        files = [self.bridge, self.run / "source.csv", self.run / "request.json", self.run / "inputs.json",
                 path / "capture.json", path / "reflex.json", path / "phase_events.json", path / "carrier_phases.json",
                 path / "presentmon.npm1", raw]
        source_args = request["arguments"]
        summary = dict(run=self.run.name, motion=motion if accepted else None, depth=depth if accepted else None,
                       offset=phase, legacy_source_depth=legacy,
                       requested_source_depth_dx11=request.get("source_depth_dx11", 0),
                       fixture_seconds=source_args[source_args.index("--seconds") + 1],
                       accepted=list(accepted.values()), rejected=rejected, etl_sha256=proof["etl_sha256"],
                       hz=self.hz, sha256={p.name: sha(p) for p in files})
        return Sample(signature, summary, accepted, [np.rint(f * 255).astype(np.uint8) for f in frames], fg_only)


@dataclass
class Sample:
    signature: tuple
    summary: dict
    accepted: dict
    frames: list
    fg_only: bool

    def pairs(self):
        pairs = {}
        for stamp, right in self.accepted.items():
            left = self.accepted.get(stamp - 2)
            if not left or not all(left[k] + 1 == right[k] for k in ("frame", "bridge", "sdk", "app")):
                continue
            if left["scan"][1] < right["scan"][0]:
                tick_ms = 1000 / self.summary["hz"]
                pairs[stamp] = dict(source_ms=tick_ms * (right["source_qpc"] - left["source_qpc"]),
                                    carrier_ms=tick_ms * (right["submitted_qpc"] - left["submitted_qpc"]))
        return pairs

    # The probe stores right B then G. Scanout order is G then right B.
    def base(self, stamp):
        return self.frames[self.accepted[stamp]["first"]]

    def generated(self, stamp):
        return self.frames[self.accepted[stamp]["first"] + 1]


def compare(actual, reference, edge):
    full = compare_raw(actual.tobytes(), reference.tobytes(), "u8", 255)
    strip = slice(edge - 8, edge + 8)
    boundary = compare_raw(actual[:, strip].tobytes(), reference[:, strip].tobytes(), "u8", 255)
    return dict(psnr_db=full["psnr_db"], identical=full["identical"], mae_8bit=full["mae"],
                edge_mae_8bit=boundary["mae"])


def averages(rows):
    metrics = {}
    for metric in ("psnr_db", "mae_8bit", "edge_mae_8bit"):
        left = [r["reconstructed"][metric] for r in rows]
        right = [r["nvof"][metric] for r in rows]
        # Preserve exact matches in the individual records. Do not cap infinite PSNR.
        if not rows or None in left + right:
            continue
        diff = [x - y for x, y in zip(left, right)]
        metrics[metric] = dict(reconstructed=mean(left), nvof=mean(right), a_minus_b=mean(diff),
                               a_better=sum(d > 0 if metric == "psnr_db" else d < 0 for d in diff))
    return metrics


def analyze(a, b, c, d=None):
    arms = (a, b, c, d) if d else (a, b, c)
    require(all(a.signature == arm.signature and a.fg_only == arm.fg_only for arm in arms),
            "different inputs, runtime, adapter, geometry, timing or settings")
    depth_modes = [arm.summary["requested_source_depth_dx11"] for arm in arms]
    if not a.summary.get("legacy_source_depth"):
        depth_modes = [mode or 1 for mode in depth_modes]
    require(depth_modes[0] == depth_modes[2] and (not d or depth_modes[1] == depth_modes[3]),
            "different source depth settings across phases of the same path")
    pairs = [arm.pairs() for arm in arms]
    rows, exclusions = [], []
    for right in sorted(pairs[0].keys() & pairs[1].keys()):
        mid = right - 1
        if not all(mid in p for p in pairs[2:]):
            continue
        # Pattern::Foreground, DX11 camera. Forward and reverse use the same moving edge.
        travel = (960 - 960 // 6 - 64) // 3 * 3
        pos = (mid * 3) % (2 * travel)
        edge = 32 + min(pos, 2 * travel - pos) - 384
        if not 8 <= edge <= 184:
            exclusions.append(dict(mid=mid, reason="edge outside ROI"))
            continue
        refs = [arm.base(mid) for arm in arms[2:]]
        same = all(np.array_equal(a.base(t), b.base(t)) for t in (mid - 1, mid + 1))
        if a.fg_only and (not same or d and not np.array_equal(*refs)):
            exclusions.append(dict(mid=mid, reason="different FG-only endpoints" if not same else "different odd bases"))
            continue
        row = dict(mid=mid, left=mid - 1, right=mid + 1, roi_edge=edge, same_endpoints=same)
        for target, ref, interval in zip(("C", "D"), refs, pairs[2:]):
            entry = row.setdefault(target, {}) if d else row
            entry["ref_ms"] = interval[mid]
            for label, arm, intervals in zip(("reconstructed", "nvof"), arms[:2], pairs[:2]):
                image = arm.generated(right)
                entry[label] = dict(**compare(image, ref, edge), **intervals[right],
                                    repeats_right=bool(np.array_equal(image, arm.base(right))),
                                    repeats_left=bool(np.array_equal(image, arm.base(mid - 1))))
        # Base disagreement is descriptive and cannot establish NR or SR accuracy.
        row["base_difference"] = compare(a.base(right), b.base(right), edge)
        if d:
            row["reference_difference"] = compare(*refs, edge)
        rows.append(row)
    mode = "FG only" if a.fg_only else "NR + SR + FG"
    result = dict(schema="nr-nexus-carrier-phase-quality/1", mode=mode, n=len(rows),
                  scope="DX11 x86 camera to Carrier XeSS-FG 2x, 192x96 SDR8 RGB",
                  reference="Odd rendered B. C reconstructed, D optional NVOF. Separate temporal histories.",
                  phase="Nominal 1/2 by exact pattern stamp, not wall-clock or display midpoint",
                  different_source_depth_settings=depth_modes[0] != depth_modes[1],
                  arm=[arm.summary for arm in arms], pairs=rows, excluded=exclusions,
                  per_arm_pair_midpoints={k: [stamp - int(k in 'AB') for stamp in sorted(p)]
                                          for k, p in zip("ABCD", pairs)},
                  common_midpoints=[r["mid"] for r in rows])
    result["averages"] = ({ref: averages([r[ref] for r in rows]) for ref in ("C", "D")} if d else averages(rows))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+", help="even reconstructed, even NVOF, odd reconstructed [, odd NVOF]")
    parser.add_argument("--output", type=Path, help="New JSON report")
    parser.add_argument("--legacy-source-depth", action="store_true",
                        help="Archived runs with independent DX11 depth and Scene Feed off in B/D")
    parser.add_argument("--links-only", action="store_true", help="Check source/Carrier/display links without pixel data")
    args = parser.parse_args()
    if args.links_only:
        for run in args.runs:
            t = Timing(run)
            linked, skipped = 0, Counter()
            for group in t.timing["groups"]:
                try:
                    link(group, t.displays, t.rows, t.source)
                    linked += 1
                except ValueError as exc:
                    skipped[str(exc)] += 1
            print(run.name, "linked", linked, "skipped", dict(skipped))
        return
    if len(args.runs) not in (3, 4) or not args.output:
        parser.error("Expected A B C [D] --output file.json")
    arms = []
    for run, feed, phase in zip(args.runs, (1, 0, 1, 0), (0, 0, 1, 1)):
        arm = Timing(run).sample(feed, phase, args.legacy_source_depth)
        arms.append(arm)
        print(run.name, sorted(arm.accepted), "rejected", arm.summary["rejected"])
    result = analyze(*arms)
    with args.output.open("x", encoding="utf-8") as file:
        json.dump(result, file, indent=2, allow_nan=False)
    print("matched", result["n"], result["averages"])
    if not result["n"]:
        raise SystemExit("No common stamps. Check rejected groups, exclusions and source gaps.")


if __name__ == "__main__":
    main()
