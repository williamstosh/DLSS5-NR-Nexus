"""Reduce same-source Upscaled Look image receipts; ROI schema is in --help."""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import sys

import numpy as np

from contracts import ContractError, artifact_path, read_json, write_json
from nr_edit_reuse import linearize_plane, srgb_decode, statistics

ARMS = {"spatial-off": (0, False), "ordinary-a": (1, False), "ordinary-b": (1, True),
        "plus-a": (2, False), "plus-b": (2, True)}
LUMA = np.array([.2126, .7152, .0722])
MV_JITTERED = 1 << 2  # NVSDK_NGX_DLSS_Feature_Flags_MVJittered


def exact_bytes(path, expected):
    raw = path.read_bytes()
    if not expected or hashlib.sha256(raw).hexdigest() != expected.lower():
        raise ContractError(f"SHA-256 mismatch: {path.name}")
    return raw


def color(raw, width, height, dxgi, encoding):
    if dxgi == 24:  # R10G10B10A2_UNORM
        bits = np.frombuffer(raw, "<u4").reshape(height, width)
        values = np.stack([(bits >> shift) & 1023 for shift in (0, 10, 20)], axis=-1) / 1023
    else:
        dtype, scale = {10: ("<f2", 1), 11: ("<u2", 65535), 28: ("u1", 255)}[dxgi]
        values = np.frombuffer(raw, dtype).reshape(height, width, 4)[..., :3].astype(np.float32) / scale
    if encoding == 0:
        values = srgb_decode(values)
    elif encoding == 2 and dxgi == 24:
        values = linearize_plane(values, {"format": "R10G10B10A2_UNORM", "encoding": "pq_bt2020_10000nits"})
    elif (encoding, dxgi) != (1, 10):
        raise ContractError("No explicit matching color transfer and physical format")
    if not np.isfinite(values).all():
        raise ContractError("Non-finite source or output color")
    return values


def fp16_source_unit(raw):
    """Normalize the producer's float32 metadata without assuming scRGB."""
    if isinstance(raw, bool) or raw is None:
        raise ContractError("FP16 source_unit_nits must be a finite nonnegative number")
    try:
        number = float(raw)
    except (TypeError, ValueError, OverflowError) as exc:
        raise ContractError("Invalid FP16 source_unit_nits") from exc
    if not np.isfinite(number) or not 0 <= number <= np.finfo(np.float32).max:
        raise ContractError("FP16 source_unit_nits must be finite and nonnegative")
    normalized = float(np.float32(number))
    if number > 0 and normalized == 0:
        raise ContractError("FP16 source_unit_nits underflows the producer's float32 scale")
    return normalized


def color_units(encoding, dxgi, source_unit_nits):
    if (encoding, dxgi) == (1, 10):
        label = ("source-linear FP16 RGB; BT.709-weighted luma in source-linear units"
                 if source_unit_nits else
                 "relative source-linear FP16 RGB; BT.709-weighted luma; no absolute nit scale")
        return label, {
            "space": "source-linear FP16",
            "luma_weights": LUMA.tolist(),
            "source_unit_nits": source_unit_nits,
            "luma_nits_per_report_unit": source_unit_nits or None,
        }
    if encoding == 2:
        return "linear BT.709 RGB and luminance after PQ decode (1 = 80 nits)", {
            "space": "PQ BT.2020 decoded to linear BT.709",
            "luma_weights": LUMA.tolist(),
            "luma_nits_per_report_unit": 80,
        }
    return "relative linear SDR RGB and BT.709-weighted luma", {
        "space": "sRGB decoded to relative linear SDR",
        "luma_weights": LUMA.tolist(),
        "luma_nits_per_report_unit": None,
    }

def bounds(rect, width, height):
    x, y, w, h = rect
    if any(type(v) is not int for v in rect) or min(x, y) < 0 or min(w, h) < 1 or x + w > width or y + h > height:
        raise ContractError(f"ROI outside frame: {rect}")
    return x, y, w, h


def crop(image, rect):
    x, y, w, h = bounds(rect, image.shape[1], image.shape[0])
    return image[y:y+h, x:x+w]


def previous_points(fields, previous, motion, rect, width, height):
    """Native Upscaled, unit replay multipliers; matches MapAccumulationMotion and ReprojectToHistory."""
    x, y, w, h = bounds(rect, width, height)
    mx, my, mw, mh = bounds(tuple(map(int, fields["motion_rect"].split(","))), motion.shape[1], motion.shape[0])
    extent = np.array([width, height], dtype=np.float32)
    grid = np.array([mw, mh], dtype=np.float32)
    yy, xx = np.mgrid[y:y+h, x:x+w]
    p = np.stack((xx, yy), axis=-1).astype(np.float32)

    def jitter(meta):
        return np.array([float(meta["jitter_x"]), float(meta["jitter_y"])], dtype=np.float32) / np.array(
            [int(meta["input_width"]), int(meta["input_height"])], dtype=np.float32)

    if fields["has_jitter"] != "1" or previous["has_jitter"] != "1":
        raise ContractError("No captured jitter for reprojection")
    j = jitter(fields)
    sample = (p + np.float32(.5)) * grid / extent + j * grid
    ok = (np.isfinite(sample) & (sample >= 0) & (sample < grid)).all(axis=-1)
    ix, iy = np.floor(np.where(ok[..., None], sample, 0)).astype(int).transpose(2, 0, 1)
    scale = np.array([float(fields["motion_scale_x"]), float(fields["motion_scale_y"])], dtype=np.float32) * extent / grid
    delta = motion[iy + my, ix + mx] * scale
    if int(fields["create_flags"]) & MV_JITTERED:
        delta += (j - jitter(previous)) * extent
    p += delta
    ok &= (np.isfinite(p) & (p >= 0) & (p <= extent - 1)).all(axis=-1)
    px, py = np.where(ok[..., None], p, 0).transpose(2, 0, 1)
    return px, py, ok


def bilinear(previous, px, py):
    x0, y0 = px.astype(int), py.astype(int)
    x1 = np.minimum(x0 + 1, previous.shape[1] - 1)
    y1 = np.minimum(y0 + 1, previous.shape[0] - 1)
    ax, ay = (px - x0)[..., None], (py - y0)[..., None]
    return ((previous[y0, x0] * (1 - ax) + previous[y0, x1] * ax) * (1 - ay)
            + (previous[y1, x0] * (1 - ax) + previous[y1, x1] * ax) * ay)


def light_metrics(times, series, selection):
    first, last = selection["pre"]
    post, end = selection["post"]
    n = len(times)
    if not (0 <= first < last < post < end < n):
        raise ContractError("Light needs disjoint pre/post sample windows, with an intervening transition")
    window = slice(last + 1, end + 1)
    origin = series["original"]
    spatial = series["spatial-off"]

    def delta(values):
        return float(np.median(values[post:end+1]) - np.median(values[first:last+1]))

    raw_before = np.median(origin[first:last+1])
    raw_step = delta(origin)
    ref_step = delta(spatial)
    noise = max(float(np.std(origin[first:last+1])), float(np.std(origin[post:end+1])))
    candidate = np.flatnonzero(np.sign(raw_step) * (origin[last+1:post+1] - raw_before)
                               > max(3 * noise, .05 * abs(raw_step), 1e-7))
    start = int(candidate[0] + last + 1) if candidate.size else None
    result = {"source_start_frame": start, "source_step": raw_step, "spatial_step": ref_step, "arms": {}}
    step = selection["kind"] == "step"
    if selection["kind"] not in ("step", "non-step"):
        raise ContractError("light.kind must be step or non-step")
    usable_step = step and start is not None and abs(ref_step) > 1e-7
    if not usable_step:
        result["step_metrics_unavailable"] = ("non-step segment" if not step else "no resolved raw onset or spatial step")
    for arm, values in series.items():
        metrics = {"response_error_vs_spatial": statistics((values - spatial)[window]),
                   "post_steady_rms": float(np.std(values[post:end+1]))}
        if usable_step:
            baseline = np.median(values[first:last+1])
            progress = (values[start:end+1] - baseline) / ref_step
            for threshold in (.5, .9):
                hit = np.flatnonzero(progress >= threshold)
                frame = int(start + hit[0]) if hit.size else None
                metrics[f"t{int(threshold * 100)}"] = (None if frame is None else
                    {"frames": frame - start, "ms": (times[frame] - times[start]) / 1e6})
            metrics["overshoot_fraction"] = float(max(0, np.max(progress) - 1))
        result["arms"][arm] = metrics
    return result


def reduce(capture, run, roi):
    report = read_json(run / "result.json")
    if report["schema"] != "nr-nexus-look-chain-replay-result/1" or report["timing"] is not False:
        raise ContractError("Expected a replay image receipt, not the timed run")
    sources = report["source_frames"]
    width, height, dxgi, encoding = (report[k] for k in ("width", "height", "color_dxgi", "hdr_mode"))
    fp16_linear = (encoding, dxgi) == (1, 10)
    source_unit_nits = fp16_source_unit(report.get("source_unit_nits")) if fp16_linear else None
    entries = {arm["name"]: arm for arm in report["arms"]}
    if len(report["arms"]) != len(ARMS) or entries.keys() != ARMS.keys():
        raise ContractError("Missing or duplicate image arms")
    if not 24 <= len(sources) <= 48:
        raise ContractError("Expected one complete 24–48 frame capture")
    for name, arm in entries.items():
        if (arm["mode"], arm["chain_exit"]) != ARMS[name] or len(arm["frames"]) != len(sources):
            raise ContractError(f"Wrong arm placement or frame count: {name}")

    names = ("original", *ARMS)
    lights = {name: [] for name in names}
    times, summaries = [], []
    previous = old_fields = None
    reveal_tracks = roi.get("reveals", {})
    frame_keys = {str(i) for i in range(len(sources))}
    for annotations in (roi.get("edges", {}), roi.get("stable", {}), *reveal_tracks.values()):
        if annotations.keys() - frame_keys:
            raise ContractError("ROI annotation references a frame outside the capture")
    for i, source in enumerate(sources):
        prefix = f"frame-{i}"
        meta = exact_bytes(capture / (prefix + ".meta"), source["meta_sha256"]).decode("utf-8").splitlines()
        fields = dict(line.split("=", 1) for line in meta)
        actual = [int(fields[k]) for k in ("source", "source_generation", "sequence", "source_ns",
                                           "recording", "recording_generation")]
        expected = [source[k] for k in ("source", "generation", "sequence", "source_ns",
                                      "recording", "recording_generation")]
        if (actual != expected or fields["schema"] != "nr-nexus-upscaled-replay-v1" or fields["complete"] != "1"
                or int(fields["frames_requested"]) != len(sources) or int(fields["index"]) != i
                or tuple(int(fields[k]) for k in ("S.width", "S.height", "S.dxgi", "encoding"))
                != (width, height, dxgi, encoding) or fields["S"] != prefix + ".S.raw"):
            raise ContractError(f"Capture/replay identity mismatch at frame {i}")
        if times and (source["source_ns"] <= times[-1] or source["sequence"] != sources[i-1]["sequence"] + 1
                      or actual[:2] != [sources[i-1]["source"], sources[i-1]["generation"]]
                      or fields["output"] != old_fields["output"] or fields["output_epoch"] != old_fields["output_epoch"]):
            raise ContractError("Replay source sequence, output or time changed")
        if fp16_linear and fp16_source_unit(fields.get("source_unit_nits")) != source_unit_nits:
            raise ContractError(f"FP16 source_unit_nits mismatch at frame {i}")
        times.append(source["source_ns"])

        values = {"original": color(exact_bytes(capture / fields["S"], source["plane_sha256"][0]),
                                    width, height, dxgi, encoding)}
        for name, arm in entries.items():
            row = arm["frames"][i]
            if (row["frame"], row["source_sequence"], row["source_ns"], row["ngx_accepted"], row["gpu_completed"]) != (
                    i, source["sequence"], times[-1], 2, True):
                raise ContractError(f"Wrong delivered frame identity: {name}/{i}")
            values[name] = color(exact_bytes(artifact_path(run, row["file"]), row["sha256"]),
                                 width, height, dxgi, encoding)
        key = str(i)
        summary = {"frame": i, "source_ns": times[-1], "reveals": {}, "edges": {}, "stable": {}}
        for label, track in reveal_tracks.items():
            if key in track:
                baseline = crop(values["spatial-off"], track[key])
                original = crop(values["original"], track[key])
                summary["reveals"][label] = {
                    name: {"residual_vs_spatial": statistics(crop(values[name], track[key]) - baseline),
                           "edit_vs_original": statistics(crop(values[name], track[key]) - original)}
                    for name in names}
        if key in roi.get("edges", {}):
            dark, bright = roi["edges"][key]
            summary["edges"] = {name: float(np.mean(crop(image, bright) @ LUMA)
                                                   - np.mean(crop(image, dark) @ LUMA))
                                for name, image in values.items()}
        if key in roi.get("stable", {}):
            rect = roi["stable"][key]
            if previous is None or fields["reset"] == "1":
                summary["stable"]["unavailable"] = "no adjacent history across the first frame or reset"
            elif fields.get("has_jitter") != "1" or old_fields.get("has_jitter") != "1":
                summary["stable"]["unavailable"] = "no captured jitter for reprojection"
            elif fields["M"] != prefix + ".M.raw" or fields["M.dxgi"] not in ("16", "34"):
                summary["stable"]["unavailable"] = "no captured native RG32F/RG16F movement"
            else:
                raw = exact_bytes(capture / fields["M"], source["plane_sha256"][1])
                dtype = "<f4" if fields["M.dxgi"] == "16" else "<f2"
                m = np.frombuffer(raw, dtype).reshape(int(fields["M.height"]), int(fields["M.width"]), 2)
                px, py, valid = previous_points(fields, old_fields, m, rect, width, height)
                source_error = crop(values["original"], rect) - bilinear(previous["original"], px, py)
                summary["stable"] = {"valid_pixels": int(valid.sum()), "roi_pixels": int(valid.size),
                    "original_reprojection_error": statistics(source_error[valid]),
                    "arms": {name: statistics((crop(values[name], rect) - bilinear(previous[name], px, py)
                                               - source_error)[valid]) for name in ARMS}}
                if not valid.any():
                    summary["stable"]["unavailable"] = "no finite in-bounds motion samples"
        if "light" in roi:
            for name in names:
                lights[name].append(float(np.mean(crop(values[name], roi["light"]["roi"]) @ LUMA)))
        summaries.append(summary)
        previous, old_fields = values, fields

    units, unit_contract = color_units(encoding, dxgi, source_unit_nits)
    summary = {"schema": "nr-nexus-look-chain-roi-reduction/1",
               "units": units, "unit_contract": unit_contract,
               "runtime_sha256": report["runtime_sha256"], "source_frames": sources,
               "rois": roi, "frames": summaries}
    for field in ("reveals", "edges", "stable", "light"):
        if not roi.get(field):
            summary.setdefault("unavailable", {})[field] = "no approved ROI"
    if reveal_tracks and "reveal_clear_rmse" not in roi:
        summary.setdefault("unavailable", {})["reveal_clear"] = "no declared linear-RGB RMSE tolerance"
    if "reveal_clear_rmse" in roi:
        threshold = float(roi["reveal_clear_rmse"])
        if not np.isfinite(threshold) or threshold < 0:
            raise ContractError("reveal_clear_rmse must be a nonnegative linear-RGB RMSE")
        summary["reveal_clear"] = {}
        for label in reveal_tracks:
            samples = [r for r in summaries if label in r["reveals"]]
            if not samples or any(b["frame"] != a["frame"] + 1 for a, b in zip(samples, samples[1:])):
                summary["reveal_clear"][label] = {"unavailable": "tracked reveal frames missing or not contiguous"}
                continue
            first = samples[0]
            result = {}
            for name in ARMS:
                above = [j for j, r in enumerate(samples)
                         if r["reveals"][label][name]["residual_vs_spatial"]["rmse"] > threshold]
                j = above[-1] + 1 if above else 0
                result[name] = ({"frames": samples[j]["frame"] - first["frame"],
                                 "ms": (samples[j]["source_ns"] - first["source_ns"]) / 1e6}
                                if j < len(samples) else {"unavailable": "still above threshold at final tracked frame"})
            summary["reveal_clear"][label] = result
    if "light" in roi:
        summary["light"] = light_metrics(times, {name: np.asarray(values) for name, values in lights.items()}, roi["light"])
        summary["light"]["series"] = lights
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        'ROI JSON: {"stable":{"7":[x,y,w,h]}, "reveals":{"name":{"8":[x,y,w,h]}}, '
        '"edges":{"8":[dark_rect,bright_rect]}, "reveal_clear_rmse": threshold, '
        '"light":{"roi":rect,"pre":[first,last],"post":[first,last],"kind":"step" or "non-step"}}. '
        "Keys are optional; indexes are the original 0-based capture indexes. "
        "Track new surfaces only across contiguous reveal frames; include sufficiently late samples."))
    for name in ("capture", "run", "rois", "output"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    try:
        if args.output.resolve().drive.upper() != "D:":
            raise ContractError("reduction output must stay on D:")
        write_json(args.output, reduce(args.capture.resolve(), args.run.resolve(), read_json(args.rois)))
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"FAIL Look replay reduction: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())