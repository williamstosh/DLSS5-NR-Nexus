"""Compare one motion source with a bounded, matched-depth refinement on the same inputs."""

from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import struct
import subprocess

import numpy as np

from scene_feed import REPLAY, bilinear, extent, format_id, load_frames, read_texture, sample_guide


def digest(path):
    with Path(path).open("rb") as src:
        return hashlib.file_digest(src, "sha256").hexdigest()


def texture(frame, role, required=False):
    matches = [t for t in frame["candidates"] if t.get("role") == role]
    if len(matches) > 1 or (not matches and required):
        raise ValueError(f"expected one {role} at frame {frame['frame']}")
    if not matches:
        return None
    if matches[0].get("frame") != frame["frame"]:
        raise ValueError(f"missing or mismatched {role} frame")
    return matches[0]


def on_color_grid(frame, item, shape):
    # Upscaled S is unjittered. Its original render-resolution guides use the current input offset.
    h, w = shape
    offset = frame["jitter"] if frame["schema"] == REPLAY else (0, 0)
    if offset is None:
        raise ValueError("missing guide jitter")
    size = item.get("rect", [0, 0, item["width"], item["height"]])[2:]
    if list(size) == [w, h] and not any(offset) and np.array_equal(extent(item), extent(frame["color"])):
        return read_texture(item)
    return sample_guide(item, frame["color"], np.arange(w)[None, :], np.arange(h)[:, None], offset)


def motion(frame, prior, role, shape):
    item = texture(frame, role, required=role == "estimated-motion")
    if item is None:
        return None
    scale = np.asarray(item.get("motion_scale"), np.float32)
    if (item["kind"] != "motion" or item.get("previous_frame") != prior["frame"]
            or scale.shape != (2,) or not np.isfinite(scale).all() or not scale.all()
            or type(item.get("jittered")) is not bool):
        raise ValueError(f"missing or incompatible {role} contract")
    plane = on_color_grid(frame, item, shape)
    if plane.shape[-1] < 2:
        raise ValueError("motion needs xy")
    field = plane[..., :2] * scale
    if item["jittered"]:
        if frame["jitter"] is None or prior["jitter"] is None:
            raise ValueError("motion needs both jitter offsets")
        field += np.asarray(frame["jitter"], np.float32) - np.asarray(prior["jitter"], np.float32)
    return field


def planes(frame):
    source = frame.get("color")
    if (not source or source.get("kind") != "color" or source.get("frame") != frame["frame"]
            or source.get("role") in ("history", "previous-color")):
        raise ValueError("missing or unbound source color")
    color = read_texture(source)
    if color.shape[2] < 3 or not np.isfinite(color[..., :3]).all():
        raise ValueError("RGB color must be finite")
    item = texture(frame, "reference-depth", required=True)
    if item["kind"] != "depth" or type(item.get("reversed")) is not bool:
        raise ValueError("unknown depth orientation")
    depth = on_color_grid(frame, item, color.shape[:2])[..., 0]
    if not item["reversed"]:
        depth = 1 - depth
    # Zero is the far clear after orienting device depth. Non-finite samples have no correspondence.
    depth = np.where((depth > 0) & (depth <= 1), depth, 0)
    if not depth.any() or np.ptp(depth[depth > 0]) == 0:
        raise ValueError("no measured depth variation")
    return color, depth


@contextmanager
def replay(args, width, height, encoding, report):
    if args.estimator == "captured":
        yield None
        return
    if encoding not in (0, 1, 2):
        raise ValueError("GPU replay requires SDR (0), linear FP16 (1) or packed PQ RGB10A2 (2)")
    dxgi = (28, 10, 24)[encoding]
    exe = args.gpu.resolve(strict=True)
    companion = (args.build / "Release/NR-Nexus/nexus-temporal.dll").resolve(strict=True)
    shaders = (args.build / "dlss5.include/embed").resolve(strict=True)
    files = [exe, companion, shaders / "temporal_guides.cso"]
    if args.estimator == "nvof":
        files.append(shaders / "temporal_nvof.cso")
    report["binaries_sha256"] = {path.name: digest(path) for path in files}
    report["upload_dxgi"] = dxgi
    with subprocess.Popen([exe, companion, shaders, args.estimator], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE) as worker:
        try:
            worker.stdin.write(struct.pack("<5I", width, height, dxgi, 1, args.vendor))
            sequence = 0

            def run(color, depth, reset):
                nonlocal sequence
                sequence += 1
                shape = (height, width) if encoding == 2 else (height, width, 4)
                if color.shape != shape or depth.shape != (height, width):
                    raise ValueError("inconsistent GPU dimensions")
                if not encoding and (color.min() < 0 or color.max() > 1):
                    raise ValueError("out-of-range SDR")
                if encoding == 2:
                    if color.dtype != np.dtype("<u4"):
                        raise ValueError("PQ replay requires packed RGB10A2 words")
                    data = color
                else:
                    data = color.astype("<f2") if encoding else np.rint(color * 255).astype("u1")
                if not np.isfinite(data).all():
                    raise ValueError("invalid GPU color")
                worker.stdin.write(struct.pack("<I", int(reset)))
                worker.stdin.write(data.tobytes())
                worker.stdin.write(depth.astype("<f4", copy=False).tobytes())
                worker.stdin.flush()
                raw = worker.stdout.read(36)
                if len(raw) != 36:
                    raise ValueError("missing GPU completion receipt")
                serial, ready, vendor, device, low, high, aw, ah, grid = struct.unpack("<9I", raw)
                identity = dict(vendor=vendor, device=device, driver=(high << 32) | low,
                                analysis=[aw, ah], nvof_grid=grid or None)
                if (serial != sequence or vendor != args.vendor or ready > 1
                        or identity != report.setdefault("adapter", identity)):
                    raise ValueError("inconsistent GPU receipt")
                if not ready:
                    return None
                raw = worker.stdout.read(height * width * 6)
                if len(raw) != height * width * 6:
                    raise ValueError("truncated guide readback")
                uv = np.frombuffer(raw, "<f2", count=width*height*2).astype(np.float32).reshape(height, width, 2)
                confidence = np.frombuffer(raw, "<f2", offset=width*height*4).astype(np.float32).reshape(height, width)
                return uv * np.array([width, height], np.float32), confidence

            yield run
            worker.stdin.write(struct.pack("<I", 0xffffffff))
            worker.stdin.flush()
            if worker.wait(timeout=15) or report["binaries_sha256"] != {path.name: digest(path) for path in files}:
                raise ValueError("GPU worker failed or inputs changed")
        finally:
            if worker.poll() is None:
                worker.kill()


def same_depth(a, b):
    return (a > 0) & (b > 0) & (np.abs(a - b) <= np.maximum(.00006, .025 * np.maximum(a, b)))


def compare(previous, current, vectors, confidence, step, native=None, masks=None, middle=None, camera=None):
    old_color, old_z = previous
    new_color, new_z = current
    h, w = new_z.shape
    y, x = np.mgrid[step//2:h:step, step//2:w:step].reshape(2, -1)
    x, y = x.astype(np.int32), y.astype(np.int32)
    fx, fy = x.astype(np.float32), y.astype(np.float32)
    z = new_z[y, x]
    base = vectors[y, x]
    if not np.isfinite(vectors).all() or not np.isfinite(confidence).all():
        raise ValueError("nonfinite estimate")
    ref = new_color[y, x, :3]
    weights = np.array([.2126, .7152, .0722], np.float32)
    old_luma = np.sum(old_color[..., :3] * weights, axis=-1)
    luma = np.sum(ref * weights, axis=-1)

    def sample(m, ids):
        px, py = fx[ids] + m[:, 0], fy[ids] + m[:, 1]
        projected, valid = bilinear(old_luma, px, py)
        ix, iy = np.where(valid, px + .5, 0).astype(int), np.where(valid, py + .5, 0).astype(int)
        d = np.where(valid, old_z[iy, ix], 0)
        error = np.abs(luma[ids] - projected) / np.maximum(1., np.abs(luma[ids]))
        return valid, d, error

    valid, d, error = sample(base, slice(None))
    matched = same_depth(z, d)
    need = valid & (z > 0) & (d > 0) & (error > .012) & ((error > .025) | ~matched | (confidence[y, x] < .35))
    improved = base.copy()
    best = error.copy()
    edges = []
    trials = 0
    for dx, dy in ((-2, 0), (2, 0), (0, -2), (0, 2)):
        u, v = np.clip(x + dx, 0, w-1), np.clip(y + dy, 0, h-1)
        neighbor = new_z[v, u]
        support = same_depth(z, neighbor)
        edges.append((z > 0) & (neighbor > 0) & ~support)
        # Four existing seeds, no additional flow pass. A neighbor must agree in both depth images.
        ids = np.flatnonzero(need & support & (confidence[v, u] >= .35))
        candidate = vectors[v[ids], u[ids]]
        # Limit local corrections to one 8px flow cell. Distant aliases can match a repeated color exactly.
        delta = np.max(np.abs(candidate - base[ids]), axis=-1)
        distinct = (delta >= .25) & (delta <= 8.)
        candidate, ids = candidate[distinct], ids[distinct]
        trials += len(ids)
        inside, old_depth, cost = sample(candidate, ids)
        accept = inside & same_depth(z[ids], old_depth) & (cost < .04) & (cost + .012 < best[ids])
        best[ids[accept]] = cost[accept]
        improved[ids[accept]] = candidate[accept]
    changed = (base != improved).any(axis=-1)
    groups = {"all": np.ones_like(valid), "matched": matched & (error <= .05),
              "out_of_bounds": ~valid, "depth_missing": valid & ((z == 0) | (d == 0)),
              "possible_reveal": (z > 0) & (d > z) & ~matched, "edge": np.logical_or.reduce(edges),
              "thin": (edges[0] & edges[1]) | (edges[2] & edges[3]), "edited": changed}
    for name, mask in (masks or {}).items():
        groups[name] = mask[y, x]
    metrics = {}
    if native is not None:
        truth = native[y, x]
        ok, nd, residual = sample(truth, slice(None))
        reliable = ok & same_depth(z, nd) & (residual <= .05)
        groups.update(native_consistent=reliable, native_unverified=~reliable)
        metrics["native_distance_px"] = (reliable, [np.linalg.norm(m - truth, axis=-1) for m in (base, improved)])
    if camera is not None:
        # The supplied transform maps unjittered current clip coordinates to the previous view.
        # Compare the previous *projected* depth with the observed prior, including camera translation.
        matrix, size, start = camera
        nx = 2 * (fx + start[0] + .5) / size[0] - 1
        ny = 1 - 2 * (fy + start[1] + .5) / size[1]
        clip = np.column_stack((nx, ny, z, np.ones_like(z))) @ matrix
        visible = (z > 0) & (clip[:, 3] > 0)
        clip /= np.where(visible, clip[:, 3], 1)[:, None]
        flow = np.column_stack(((clip[:, 0] - nx) * .5 * size[0], (ny - clip[:, 1]) * .5 * size[1]))
        inside, measured, _ = sample(flow, slice(None))
        supported = visible & inside & (clip[:, 2] <= 1) & same_depth(clip[:, 2], measured)
        groups["camera_depth_consistent"] = supported
        if native is not None:
            deviation = np.linalg.norm(flow - truth, axis=-1)
            groups["camera_native_agree"] = supported & reliable & (deviation <= 1.5)
            groups["camera_native_diverge"] = supported & reliable & (deviation > 1.5)
        metrics["camera_distance_px"] = (supported, [np.linalg.norm(m - flow, axis=-1) for m in (base, improved)])
    rgb, holdout = [], []
    interior = valid.copy()
    for m in (base, improved):
        old, inside = bilinear(old_color[..., :3], fx + m[:, 0], fy + m[:, 1])
        valid = valid & inside
        rgb.append(np.mean(np.abs(ref - old), axis=-1))
        if middle is not None:
            left, ok1 = bilinear(old_color[..., :3], fx + .5*m[:, 0], fy + .5*m[:, 1])
            right, ok2 = bilinear(new_color[..., :3], fx - .5*m[:, 0], fy - .5*m[:, 1])
            interior &= ok1 & ok2
            holdout.append(np.mean(np.abs(middle[y, x, :3] - .5*(left + right)), axis=-1))
    metrics["warp_rgb_mae"] = valid, rgb
    if middle is not None:
        metrics["midpoint_rgb_mae"] = interior, holdout
    result = {"samples": len(z), "changed": int(changed.sum()), "seed_trials": trials, "groups": {}}
    for name, group in groups.items():
        row = {"count": int(group.sum()), "changed": int((group & changed).sum())}
        for key, (usable, (a, b)) in metrics.items():
            subset = usable & group
            if subset.any():
                row[key] = dict(n=int(subset.sum()), a=float(a[subset].mean(dtype=np.float64)),
                                b=float(b[subset].mean(dtype=np.float64)),
                                worse=int((b[subset] > a[subset] + 1e-6).sum()))
        result["groups"][name] = row
    return result


def summarize(rows):
    result = {key: sum(row[key] for row in rows) for key in ("samples", "changed", "seed_trials")}
    groups = {}
    for row in rows:
        for name, group in row["groups"].items():
            total = groups.setdefault(name, {"count": 0, "changed": 0})
            for key, value in group.items():
                if key in ("count", "changed"):
                    total[key] += value
                    continue
                s = total.setdefault(key, dict(n=0, a=0., b=0., worse=0))
                for field in ("n", "worse"):
                    s[field] += value[field]
                for arm in ("a", "b"):
                    s[arm] += value[arm] * value["n"]
    for group in groups.values():
        for m in group.values():
            if isinstance(m, dict):
                m["a"] /= m["n"]
                m["b"] /= m["n"]
    result["groups"] = groups
    return result


def analyze(frames, args):
    if len(frames) < 2 or args.step < 1 or args.step > 32:
        raise ValueError("need a sequence and a sampling step from 1 to 32")
    first = frames[0]
    identity = ("api", "session", "stream", "view", "source_generation", "output_epoch", "encoding", "qpc_frequency")
    if any(not f.get("color") for f in frames):
        raise ValueError("unbound source color")
    layout = format_id(first["color"]["format"])
    times = []
    clock = "source_ns" if first.get("source_ns") is not None else "qpc"
    if any(f.get(clock) is not None for f in frames):
        times = [f.get(clock) for f in frames]
        if not all(type(t) is int and t > 0 for t in times) or min(np.diff(times)) <= 0:
            raise ValueError(f"missing or non-monotonic {clock}")
    crop = ("width", "height", "rect", "source_width", "source_height", "x", "y", "stage", "shader", "binding", "role")
    for left, right in zip(frames, frames[1:]):
        if (right["frame"] != left["frame"] + 1 or any(left.get(k) != right.get(k) for k in identity)
                or any(left["color"].get(k) != right["color"].get(k) for k in crop)
                or layout != format_id(right["color"]["format"])):
            raise ValueError("noncontiguous or mixed source")
    report = dict(schema="motion-ab/1", input_schema=first["schema"], source_format=layout,
                  tool_sha256=digest(__file__), reader_sha256=digest(Path(__file__).with_name("scene_feed.py")),
                  api=first["api"], numpy_version=np.__version__, clock=clock if times else None,
                  qpc_frequency=first.get("qpc_frequency"),
                  encoding=first.get("encoding"), estimator=args.estimator, step=args.step,
                  evidence="STATIC" if args.estimator == "captured" else "NATIVE_GPU+STATIC",
                  midpoint=args.midpoint, frames=[], pairs=[], skipped=[])
    if args.midpoint:
        if args.estimator == "captured":
            raise ValueError("held-out test requires re-estimation on decimated endpoints")
        if len(times) < 3:
            raise ValueError("held-out test requires increasing source_ns or QPC")
        median = np.median(np.diff(times))
        report["median_interval_ticks"] = float(median)
    for frame in frames:
        inputs = [frame["color"], *[item for item in frame["candidates"] if item.get("role") in
                  ("reference-depth", "native-motion", "estimated-motion", "confidence", "dynamic-mask", "disocclusion-mask")]]
        fingerprints = []
        for item in inputs:
            fingerprint = {key: item[key] for key in (*crop, "format", "footprint_format", "row_pitch",
                           "frame", "previous_frame", "motion_scale", "jittered", "reversed") if key in item}
            fingerprint["sha256"] = digest(item["file"])
            fingerprints.append(fingerprint)
        report["frames"].append(dict(frame=frame["frame"], reset=frame["reset"], jitter=frame["jitter"],
                                     source_ns=frame.get("source_ns"), qpc=frame.get("qpc"), inputs=fingerprints))
    current = planes(first)
    h, w = current[1].shape
    if args.step > min(h, w):
        raise ValueError("sampling step too large for source extent")
    report["extent"] = [w, h]
    spacing = 2 if args.midpoint else 1
    with replay(args, w, h, first.get("encoding"), report) as run:
        for i in range(0, len(frames), spacing):
            frame = frames[i]
            middle = None
            reset = i == 0 or any(f["reset"] for f in frames[i-spacing+1:i+1])
            if i:
                prior = frames[i-spacing]
                previous, current = current, planes(frame)
                if previous[0].shape != current[0].shape:
                    raise ValueError("color extent changed")
            if run is not None:
                estimate = run(*current, reset)
            elif not reset:
                confidence = texture(frame, "confidence", required=True)
                if confidence.get("previous_frame") != prior["frame"]:
                    raise ValueError("confidence paired to wrong source")
                estimate = (motion(frame, prior, "estimated-motion", (h, w)),
                            on_color_grid(frame, confidence, (h, w))[..., 0])
            if reset or estimate is None:
                report["skipped"].append(dict(frame=frame["frame"], reason="reset" if reset else "warming"))
                continue
            if args.midpoint:
                if np.max(np.abs(np.diff(times[i-2:i+1]) - median)) > .15 * median:
                    report["skipped"].append(dict(frame=frame["frame"], reason="irregular_cadence"))
                    continue
                middle = read_texture(frames[i-1]["color"])
                if middle.shape != current[0].shape or not np.isfinite(middle[..., :3]).all():
                    raise ValueError("invalid held-out frame")
            native = None if args.midpoint else motion(frame, prior, "native-motion", (h, w))
            masks = {}
            for role in ("dynamic-mask", "disocclusion-mask"):
                mask = texture(frame, role)
                if mask is not None and not args.midpoint:
                    array = read_texture(mask)
                    if array.shape != (h, w, 1) or not np.isfinite(array).all():
                        raise ValueError("invalid independent mask")
                    masks[role] = array[..., 0] >= .5
            camera = None
            declared = frame.get("camera")
            if (not args.midpoint and isinstance(declared, dict)
                    and declared.get("convention") == "d3d-row-vector-unjittered-reversed-z"):
                transform = np.asarray(declared["clip_to_previous_clip"], np.float32).reshape(4, 4)
                if (declared.get("previous_frame") != prior["frame"] or not np.isfinite(transform).all()
                        or np.linalg.matrix_rank(transform) != 4
                        or not all(texture(f, "reference-depth")["reversed"] for f in (frame, prior))):
                    raise ValueError("invalid or mismatched camera matrix")
                camera = (transform, *extent(frame["color"]))
                report["frames"][i]["camera_sha256"] = hashlib.sha256(transform.tobytes()).hexdigest()
            pair = compare(previous, current, *estimate, args.step, native, masks, middle, camera)
            pair.update(previous_frame=prior["frame"], frame=frame["frame"])
            if middle is not None:
                pair["middle_frame"] = frames[i-1]["frame"]
            report["pairs"].append(pair)
    report["summary"] = summarize(report["pairs"])
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path, help="Scene Feed manifest or Upscaled replay directory")
    parser.add_argument("report", type=Path, help="new JSON output path")
    parser.add_argument("--estimator", choices=("amd", "nvof", "captured"), default="captured")
    parser.add_argument("--gpu", type=Path, help="motion_ab_gpu.exe from build-motion-ab.ps1")
    parser.add_argument("--build", type=Path, default=Path(__file__).resolve().parents[2] / "build")
    parser.add_argument("--vendor", type=lambda v: int(v, 0), default=0x10de)
    parser.add_argument("--step", type=int, default=1, help="sample every Nth column and row")
    parser.add_argument("--midpoint", action="store_true", help="test even endpoints against held-out odd originals")
    args = parser.parse_args()
    if args.estimator != "captured" and not args.gpu:
        parser.error("GPU replay requires --gpu")
    if args.report.exists():
        parser.error("choose a new report path")
    report = analyze(load_frames(args.capture), args)
    with args.report.open("x", encoding="utf-8") as output:
        json.dump(report, output, allow_nan=False, indent=2)
    if not report["pairs"]:
        raise SystemExit("No eligible pairs. See skipped reasons.")
    print(json.dumps({"pairs": len(report["pairs"]), "summary": report["summary"]}, allow_nan=False))


if __name__ == "__main__":
    main()
