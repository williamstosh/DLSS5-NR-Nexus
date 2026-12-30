"""Run the pinned MFG-Unlocker analyzer on a raw census or an observed UE4 dispatch window."""

from __future__ import annotations

from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re
import sys
from types import ModuleType

import numpy as np

from scene_feed import extent, read_texture, ue4_project, ue4_velocity


VENDOR = Path(__file__).resolve().parents[2] / "third_party" / "mfg-unlocker"
SCRIPT = "tests/analyze_scenefeed_census.py"
FIELDS = ("camera", "game", "game_residual_gt_half_px")
CENSUS_FILE = "census.jsonl"
CENSUS_SCHEMA = "nr-nexus.scene-census.v1"


def load_analyzer():
    """Only execute the bytes checked against the repository's lock, never a capture's code."""
    source = dict(repository="https://github.com/dashdogy/MFG-Unlocker", path=SCRIPT, verified=False)
    try:
        lock = json.loads((VENDOR / "upstream.lock.json").read_text(encoding="utf-8-sig"))
        commit = lock["commit"]
        expected = lock["files"][SCRIPT]["sha256"]
        if (lock["repo"] != source["repository"] or not isinstance(lock["version"], str)
                or not isinstance(commit, str) or not re.fullmatch("[a-f0-9]{40}", commit)):
            return None, dict(source, reason="invalid_upstream_identity")
        raw = (VENDOR / SCRIPT).read_bytes()
    except (OSError, ValueError, TypeError, KeyError):
        return None, dict(source, reason="missing_analyzer_or_invalid_lock")
    digest = hashlib.sha256(raw).hexdigest()
    source.update(version=lock["version"], commit=commit, sha256=digest)
    if digest != expected:
        return None, dict(source, reason="analyzer_hash_mismatch")
    # Register under a private name for dataclass annotations without altering the module search path.
    name = "_nr_census_" + digest
    if name not in sys.modules:
        module = ModuleType(name)
        module.__file__ = str(VENDOR / SCRIPT)
        sys.modules[name] = module
        try:
            exec(compile(raw, module.__file__, "exec"), module.__dict__)
        except Exception:
            del sys.modules[name]
            raise
    source["verified"] = True
    return sys.modules[name], source


def _census_reader(folder):
    dash, source = load_analyzer()
    if dash is None:
        raise ValueError(f"Census analyzer unavailable: {source['reason']}")
    # Upstream checks plain dump names. Also keep local replay inside the selected capture.
    for path in folder.iterdir():
        if (path.name.lower() == CENSUS_FILE or path.suffix.lower() == ".bin") and path.resolve() != path:
            raise ValueError("Census file points outside the sample")
    return dash, source


def verify_capture(folder, status, pid):
    """Check the completed DEV transfer using the original JSONL and SFDUMP1 readers, without fitting."""
    dash, source = _census_reader(folder)
    census = dash.read_census(folder)
    header = census.session or {}
    if (header.get("schema") != CENSUS_SCHEMA or status["schema"] != CENSUS_SCHEMA
            or header.get("version") != dash.FORMAT_VERSION
            or header.get("api") != status["api"] or header.get("pid") != pid
            or header.get("session") != status["session"]):
        raise ValueError("Census metadata does not belong to this session")
    records = dash.records_report(census)
    if (records["session"] != 1 or records["bad_lines"] or records["refused"]
            or records["burst"] != status["saved"] or len(census.bursts) * 3 != status["saved"]
            or any(len(frames) != 3 for frames in census.bursts.values())):
        raise ValueError("Incomplete census frame records")
    dumps = dash.dump_counts(census, dash.audit_dumps(census))
    if dumps["missing"] or dumps["corrupt"] or dumps["invalid_record"]:
        raise ValueError("Incomplete census dump transfer")
    # A skipped or unobserved field is a valid capture result. The analyzer reports its scope.
    return dict(records=records, dumps=dumps, analyzer=source, file=CENSUS_FILE,
                frames=[dict(burst=burst, index=index, frame=row["frame"])
                        for burst, frames in sorted(census.bursts.items()) for index, row in sorted(frames.items())])


def _inventory(dash, folder, session, layers=None):
    """List timeline resources too, including ones with no readable dump or recognized velocity binding."""
    census = dash.read_census(folder)
    audit = dash.audit_dumps(census)
    if layers:
        layers.census(dash, folder, census, audit)
    layouts = defaultdict(list)
    for timeline in census.timelines:
        resources = timeline.get("resources")
        for row in resources if isinstance(resources, list) else []:
            rid = dash.int_field(row, "id", 0)
            if rid is not None:
                layout = {key: dash.int_field(row, key) for key in ("w", "h", "format", "samples")}
                if layout not in layouts[rid]:
                    layouts[rid].append(layout)
    dumps = defaultdict(Counter)
    for ref in audit.refs:
        dumps[ref.resource][ref.kind if ref.status == "ok" else ref.status] += 1
    ids = sorted(layouts.keys() | dumps.keys() | audit.skipped_resources.keys())
    structure = dash.resource_structure(census, session["depth"]["resource"], session["session"]["api"] == "d3d12", ids)
    return [dict(resource=rid, layouts=layouts[rid], dumps=dict(dumps[rid]),
                 skipped=dict(audit.skipped_resources.get(rid, {})), **structure[rid]) for rid in ids]


def analyze_census(folder, layers=None):
    """Keep upstream source checks, candidate fits and negative controls, independent of any game profile."""
    folder = folder.resolve(strict=True)
    dash, source = _census_reader(folder)
    report = dash.build_report([folder])
    session = report["sessions"][0]
    if session["status"] == "analyzed":
        report["inventory"] = _inventory(dash, folder, session, layers)
    if layers:
        report["layers"] = layers.report()
    # A joint frame-generation feasibility verdict is not an inventory of individual usable fields.
    observed = dict(velocity_candidates=len(session["velocity"]["candidates"]),
                    depth=session["depth"]["status"], matrices=session["matrices"]["records_total"],
                    passes=session["passes"]["passes_total"], motion_pairs=session["pairs"]["real_motion"])
    report.update(schema="nr-nexus.scene-census-analysis.v1", mode="census", scope="offline_observations_only", source=source,
                  status=session["status"], observed=observed)
    return report


def roi_transform(matrix, origin, roi, size, jitter):
    """Express a full active-grid row-vector transform in the saved crop's clip coordinates."""
    to_full = np.eye(4)
    to_full[[0, 1], [0, 1]] = roi / size
    to_full[3, :2] = ((2 * origin + roi) / size - 1) * [1, -1]
    offset = np.eye(4)
    offset[3, :2] = jitter * [2, -2] / roi
    return to_full @ matrix @ np.linalg.inv(to_full) @ offset


def _timeline(frame):
    # This is one selected compute dispatch. Never infer counts for the other passes in its frame.
    srv = [[int(view["binding"].rsplit(".", 1)[1]), view["id"]] for view in frame["inputs"]]
    uav = [view["id"] for view in frame["outputs"]]
    return {"frame": frame["frame"], "dispatches": 1, "passes": [{"csrv": srv, "uav": uav}]}


def _add_fields(dash, lattice, old, frame, motion, depth, origin, roi, size):
    camera = frame["_ue4"]
    z = dash.sample_at_lattice(depth, lattice).astype(np.float64)
    rg = dash.sample_at_lattice(read_texture(motion)[..., :2], lattice)
    valid = (z > 0) & (z <= 1)
    written = valid & (rg[:, 0] > 0)
    jitter = old["_ue4"]["jitter"] - camera["jitter"]
    projected, _ = ue4_project(lattice.px, lattice.py, z, origin, size, camera["matrix"])
    holes = valid & ~written & np.isfinite(projected).all(axis=1)
    game = ue4_velocity(rg, size)
    residual = written & (np.linalg.norm(game - projected, axis=1) > .5)
    # The matrix audit and motion audit use different projections and exactly the same camera mask.
    lattice.depth = np.where(holes, z, np.nan)
    transform = roi_transform(camera["matrix"], origin, roi, size, jitter)
    lattice.timeline_cur = {"matrices": [{"buffer": 1, "offset": 122 * 16, "class": "near_identity",
                                          "m": transform.ravel().tolist()}]}
    counts = {}
    for index, (field, mask) in enumerate(((projected, holes), (game, written), (game, residual))):
        lattice.rg[index] = np.where(mask[:, None], field + jitter, np.nan).astype(np.float32)
        counts[FIELDS[index]] = int(mask.sum())
    return counts


def _comparison(nexus, matrices, camera, depths, minimum):
    best = next(iter(matrices["best"]), None)
    missing, conflicts = [], []
    if not best or best["pairs_counted"] < minimum:
        missing.append("matrix_pairs")
    elif not best["accepted"]:
        conflicts.append("matrix_rejected")
    elif (best["layout"], best["direction"]) != ("col", "direct"):
        conflicts.append("different_matrix_transform")
    if camera["pairs_counted"] < minimum:
        missing.append("camera_pairs")
    elif not camera["passed"]:
        conflicts.append("camera_rejected")
    elif camera["winner"]["label"] != "raw/pixels/x+/y+":
        conflicts.append("different_motion_decode")
    if (camera["frame_pairing"] or {}).get("off_by_one_suspected"):
        conflicts.append("camera_timing")
    for depth in depths:
        if not depth["depth_ok"]:
            conflicts.append("depth_" + depth["status"])
        elif depth["reversed"] is None:
            missing.append("depth_orientation")
        elif not depth["reversed"]:
            conflicts.append("opposite_depth_orientation")
    if nexus == "rejected" and matrices["accepted"] and camera["passed"]:
        conflicts.append("nexus_rejected")
    elif nexus not in ("candidate", "pass"):
        missing.append("nexus_candidate_or_pass")
    status = "conflict" if conflicts else "insufficient" if missing else "consistent"
    return dict(status=status, nexus=nexus, insufficient=missing, conflicts=conflicts)


def _window(dash, observations, nexus):
    first, color = observations[0][:2]
    roi = np.array(color.get("rect", [0, 0, color["width"], color["height"]])[2:])
    origin = extent(color)[1].astype(np.float64)
    size = np.asarray(first["_ue4"]["size"], np.float64)
    run = dash.ImageRun("cs.srv.1", None)
    census = dash.Census(Path(), "selected_dispatches")
    audit = dash.DumpAudit()
    stats = defaultdict(dash.DepthStats)
    totals = Counter()
    window = dict(session=first["session"], stream=first["stream"], view=first["view"],
                  first_frame=first["frame"], last_frame=observations[-1][2]["frame"],
                  origin=origin.astype(int).tolist(), crop=roi.tolist(), render_size=first["_ue4"]["size"])
    if min(roi) < dash.MIN_DUMP_SIDE or roi.prod() > dash.MAX_DUMP_TEXELS:
        return dict(window, comparison=dict(status="insufficient", nexus=nexus,
                                            insufficient=["unsupported_crop"], conflicts=[]))
    previous = read_texture(color)
    for i in range(len(observations) + 1):
        if i:
            old, _, frame, color, motion = observations[i - 1]
        else:
            frame = first
        census.timelines.append(_timeline(frame))
        texture = frame["_ue4"]["depth"]
        depth = read_texture(texture)[..., 0]
        ref = dash.DumpRef(Path(texture["file"]).name, "depth", texture["id"], "pass_read", *roi.tolist(),
                           *extent(texture)[0].astype(int).tolist(), texture["format"], 1, 0, i, frame["frame"], "ok")
        dash.update_depth_stats(stats[ref.resource], depth, ref)
        audit.refs.append(ref)
        if not i:
            continue
        current = read_texture(color)
        cur, prev = dash.normalized_scene_pair(current, previous)
        previous = current
        entry = dict(frame=frame["frame"], pair=i - 1, burst=0)
        run.pair_entries.append(entry)
        # The capture has neither a first_read nor a present dump. Attach the actual pass samples below.
        dash.measure_run_pair(run, entry, 0, i - 1, frame["frame"], cur, prev, {}, None, [], [], [], None, set())
        lattice = run.lattices[-1]
        entry["samples"] = _add_fields(dash, lattice, old, frame, motion, depth, origin, roi, size)
        totals.update(entry["samples"])
        if i > 1:
            prior = run.lattices[-2]
            prior.rg_offset[1] = lattice.rg
            lattice.rg_offset[-1] = prior.rg

    depths = [dash.build_depth_report(value, rid, "cs.srv.2", audit, census, run.lattices, False)
              for rid, value in stats.items()]
    passes = dash.analyze_passes(census, "d3d11", None, set())
    ids = sorted({rid for t in census.timelines for _, rid in t["passes"][0]["csrv"]})
    resources = dash.resource_structure(census, None, False, ids)
    floor, noise = dash.photometric_noise_floor(run.lattices)
    matrices = dash.analyze_matrices(run.lattices, len(run.moving_pairs), "d3d11", floor)
    matrices.pop("_won_pairs")
    velocity = {}
    for index, field in enumerate(FIELDS):
        # Each array contains decoded XY in crop pixels. No source-sized UV rescaling or regression.
        acc = dash.VelocityAccumulator(index, src_w=int(roi[0]), src_h=int(roi[1]), src_format=16)
        result = dash.photometric_audit(index, acc, None, run.lattices, floor)
        result.pop("_won_pairs")
        velocity[field] = dict(result, sampled_points=totals[field])
    window.update(states=dict(run.states), pairs=run.pair_entries, noise=noise, depth=depths,
                  captured_dispatches=passes["passes_total"],
                  observed_srv_reads={rid: v["passes_reading"] for rid, v in resources.items()},
                  matrices=matrices, velocity=velocity,
                  comparison=_comparison(nexus, matrices, velocity["camera"], depths, dash.MIN_MOVING_FRAMES))
    return dash.clean_for_json(window, Counter())


def audit_camera(dash, entry, observations):
    """Never bridge a rejected pair, a missing frame, a view change or a capture boundary."""
    if entry.get("independent") is False:
        return dict(status="unavailable", reason="training_samples_reused")
    windows = []
    for pair in observations:
        if not windows or windows[-1][-1][2] is not pair[0]:
            windows.append([])
        windows[-1].append(pair)
    results = [_window(dash, window, entry["status"]) for window in windows]
    if not any("matrices" in result for result in results):
        return dict(status="unavailable", reason="unsupported_crop" if results else "no_pairs", windows=results)
    return dict(status="measured", windows=results)
