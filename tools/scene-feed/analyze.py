"""Rank captured guide bindings, then replay a frozen shortlist on a second capture."""

from __future__ import annotations

import argparse
from collections import defaultdict
import hashlib
import json
import math
from pathlib import Path
import sys

import numpy as np
from PIL import Image, ImageDraw

from dash_census import CENSUS_FILE, analyze_census, audit_camera, load_analyzer
from layer_view import Layers
from scene_feed import REPLAY, bilinear, extent, format_id, load_frames, read_texture, sample_guide, ue4_project, ue4_velocity
from temporal_passes import FIVE_TAP_PROFILE, assess_temporal_passes


REPORT = "scene-feed-analysis/1"
RULES = "scene-feed-rules/1"
UNKNOWN = "unknown"
MIN_POINTS = 2000
MIN_PAIRS = 2
LONG_WINDOW = 12
CAMERA = {"encoding": "stray-ue4-camera", "matrix": "b1.c122", "projection": "b1.c32",
          "mask": "t3.r == 0", "raster_offset": "previous_minus_current_b1.c126", "jittered": False}
FILTER_CAMERA = dict(CAMERA, encoding="ue4-native-gaussian5-camera/1", phase_check="b0.c10..14.x")
CAMERA_DECODES = (CAMERA, FILTER_CAMERA)


def _key(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), allow_nan=False)


def _digest(value):
    return hashlib.sha256(_key(value).encode()).hexdigest()


def _binding(f, t):
    # IDs and pass ordinals describe observations. They cannot identify a resource in another run.
    fields = {k: t.get(k, f.get(k, UNKNOWN)) for k in ("stage", "source", "shader", "shader_bytes", "binding",
                                                       "role", "storage_format", "mip")}
    fields.update(format=format_id(t["format"]), extent=extent(t)[0].astype(int).tolist())
    return fields


def _track_key(f, color, motion):
    return {"api": f["api"], "schema": f["schema"], "color": _binding(f, color),
            "motion": _binding(f, motion)}


def _colors(f):
    if f["color"]:
        return [f["color"]]
    return [t for t in f["candidates"] if t["kind"] == "color"]


def _luma(texture):
    rgb = read_texture(texture)
    if rgb.shape[2] < 3 or not np.isfinite(rgb[..., :3]).all():
        raise ValueError("color must contain finite RGB")
    content = hashlib.sha256(np.ascontiguousarray(rgb[..., :3])).hexdigest()
    return rgb[..., :3] @ np.array([.2126, .7152, .0722], np.float32), content


def _grid(h, w, limit=32000):
    step = max(1, math.ceil(math.sqrt(h * w / limit)))
    y, x = np.mgrid[step//2:h:step, step//2:w:step]
    return x, y


def _attach_camera(f, temporal):
    """Use the active render and output rectangles to distinguish TAA from upsampling."""
    if temporal["status"] != "read_only_match" and temporal["reasons"] != ["missing_adjacent_dispatch"]:
        return
    signature = (temporal["shader"], f.get("shader_bytes"))
    five_tap = temporal["profile"] == FIVE_TAP_PROFILE
    # The same six-input TAA shader also runs with a smaller active render grid.
    taa = signature == ("0x3de48fae", 10864)
    upscaling = temporal["lower_resolution"] and (taa or signature == ("0x0f76ba02", 10292))
    if five_tap:
        if type(signature[1]) is not int or signature[1] <= 0:
            temporal["camera_rejection"] = "missing_shader_length"
            return
    elif upscaling:
        # TAAU keeps scene guides on the render grid and previous history on the output grid.
        # Independently check the two rectangles before assigning a pixel scale to camera motion.
        globals_file, = (cb["file"] for cb in f["constant_buffers"] if cb["slot"] == 0)
        g = np.fromfile(globals_file, "<f4", count=29 * 4).reshape(-1, 4)
        render = np.array(temporal["rendered_size"])
        target = np.array(temporal["output_size"])
        history = np.array(temporal["output_allocation"])
        if (not np.array_equal(g[20].view("<u4"), [0, 0, *(render - 1)])
                or not np.array_equal(g[21, :2], history) or not np.array_equal(g[27, :2], render)
                or not np.allclose(g[21, 2:] * history, 1) or not np.allclose(g[27, 2:] * render, 1)
                or np.any(g[26, :2] != 0)
                or not np.allclose(g[28, 2:], [render[0] / target[0], target[0] / render[0]], rtol=1e-5)):
            temporal["camera_rejection"] = "inconsistent_taau_extents"
            return
    elif not taa or temporal["rendered_size"] != temporal["output_size"]:
        return
    views = {t.get("binding"): t for t in f["candidates"]}
    if any(f"cs.srv.{i}" not in views for i in (1, 2, 3)):
        return
    color, depth, motion = [views[f"cs.srv.{i}"] for i in (1, 2, 3)]
    size = np.asarray(temporal["rendered_size"], np.float64)
    if five_tap:
        history = views.get("cs.srv.5")
        crop = ("x", "y", "width", "height", "rect")
        if (len(views) != len(f["candidates"]) or not history or history.get("source") != "d3d11.srv"
                or history.get("kind") != "color" or any(history.get(k) != color.get(k) for k in crop)):
            temporal["camera_rejection"] = "missing_matching_history_crop"
            return
    if (not depth.get("depth_stencil") or any(t.get("source") != "d3d11.srv" for t in (color, depth, motion))
            or any(t.get(k) != color.get(k) for t in (depth, motion) for k in ("x", "y", "width", "height", "rect"))
            or np.any(extent(color)[1] + [color["width"], color["height"]] > size)):
        return
    view_file, = (cb["file"] for cb in f["constant_buffers"] if cb["slot"] == 1)
    view = np.fromfile(view_file, "<f4").reshape(-1, 4)
    raster = view[28:32].copy()
    raster[2, :2] = 0
    projection = view[32:36]
    matrix = view[122:126].astype(np.float64)
    near = float(projection[3, 2])
    if (not np.array_equal(raster, projection) or not np.isfinite(projection).all()
            or min(projection[0, 0], projection[1, 1], near, matrix[3, 3], np.linalg.det(matrix)) <= 0
            or (five_tap and not np.allclose(matrix[:, 2], [0, 0, 1, 0], atol=1e-6))
            or not np.array_equal(projection, [[projection[0, 0], 0, 0, 0], [0, projection[1, 1], 0, 0],
                                               [0, 0, 0, 1], [0, 0, near, 0]])):
        temporal["camera_rejection"] = "inconsistent_reversed_projection"
        return
    z = read_texture(depth)[..., 0]
    packed = read_texture(motion)[..., :2]
    valid = (z > 0) & (z <= 1)
    if five_tap and (valid.sum() < MIN_POINTS or np.ptp(z[valid]) < 1e-6):
        temporal["camera_rejection"] = "insufficient_depth_variation"
        return
    written = valid & (packed[..., 0] > 0)
    # Count full-ROI writes separately from sampled camera evidence. Encoded zero is a real write.
    x, y = _grid(*z.shape)
    origin = extent(color)[1]

    camera, predicted_z = ue4_project(x, y, z[y, x], origin, size, matrix)
    camera[~valid[y, x] | written[y, x]] = np.nan
    wy, wx = np.nonzero(written)
    game = ue4_velocity(packed[wy, wx], size)
    residual = np.linalg.norm(game - ue4_project(wx, wy, z[wy, wx], origin, size, matrix)[0], axis=-1)
    f["_ue4"] = dict(field=camera, matrix=matrix, predicted_z=predicted_z,
                     jitter=np.array(temporal["jitter_px_candidate"]), depth=depth,
                     adjacent=temporal["status"] == "read_only_match", size=size.astype(int).tolist())
    if five_tap:
        f["_ue4"]["history"] = history
        temporal["camera_profile"] = FIVE_TAP_PROFILE
        temporal["velocity_decode"] = "ue4_hypothesis_only"
    elif upscaling:
        f["_ue4"]["taau"] = dict(output_size=target.tolist(), history_allocation=history.tolist(),
                                 history_binding="cs.srv.5", output_binding="cs.uav.0")
        temporal["camera_profile"] = "stray-taau"
    else:
        temporal["camera_profile"] = "stray-taa"
    temporal["motion_sources"] = dict(near=near, reversed=True, roi_pixels=z.size, game_pixels=int(written.sum()),
                                      invalid_depth=int((~valid).sum()), camera_pixels=int((valid & ~written).sum()),
                                      game_gt_half_px=int((np.linalg.norm(game, axis=-1) > .5).sum()),
                                      game_camera_residual_gt_half_px=int((residual > .5).sum()),
                                      dynamic_objects="unverified")


def _scales(t, color):
    if t.get("_camera"):
        yield t["_camera"]
        return
    full = extent(color)[0]
    if "motion_scale" in t:
        scale = np.asarray(t["motion_scale"], dtype=np.float32)
        if scale.shape != (2,) or not np.isfinite(scale).all() or not scale.all():
            raise ValueError("invalid declared motion_scale")
        yield {"encoding": "declared", "scale": scale.tolist(), "bias": 0,
               "jittered": t.get("jittered", UNKNOWN)}
        return
    modes = {"pixel": (np.ones(2), 0), "uv": (full, 0), "ndc": (full * .5, 0)}
    grid_scale = full / extent(t)[0]
    if not np.allclose(grid_scale, 1):
        modes["guide-pixel"] = (grid_scale, 0)
    if format_id(t["format"]) in (11, 24, 28, 35, 49):
        # UE-style packed velocity reserves zero for unpopulated texels.
        modes["ue-rg"] = (full / .499, 32767 / 65535)
        modes["biased-uv"] = (full, .5)
    for name, (scale, bias) in modes.items():
        for signs in ((1, 1), (-1, -1), (-1, 1), (1, -1)):
            yield {"encoding": name, "scale": (scale * signs).tolist(), "bias": bias, "jittered": UNKNOWN}


def _decode(raw, option, previous, current):
    if option in CAMERA_DECODES:
        return current["_ue4"]["field"] + (previous["_ue4"]["jitter"] - current["_ue4"]["jitter"])
    if raw.shape[-1] < 2:
        raise ValueError("motion requires at least two channels")
    field = (raw[..., :2] - option["bias"]) * np.asarray(option["scale"], np.float32)
    if option["encoding"] == "ue-rg":
        field[raw[..., 0] == 0] = np.nan
    if option["jittered"] is True:
        if previous["jitter"] is None or current["jitter"] is None:
            raise ValueError("missing jitter for declared jittered motion")
        field += np.subtract(current["jitter"], previous["jitter"])
    return field


def _measure(prev, curr, x, y, motion):
    projected, valid = bilinear(prev, x + motion[..., 0], y + motion[..., 1])
    count = int(valid.sum())
    info = {"valid": count, "coverage": count / valid.size}
    if count < MIN_POINTS or count < valid.size * .12:
        return dict(info, reason="insufficient_valid_support")
    cur = curr[y, x]
    zero = abs(cur - prev[y, x])
    error = abs(cur - projected)
    # Normalize the activity gate to the observed range for wide linear HDR values.
    white = max(float(np.percentile(abs(cur), 95)), .25)
    base = float(zero[valid].mean())
    cost = float(error[valid].mean())
    info.update(zero_mae=base, warp_mae=cost, activity=base / white)
    if info["activity"] < .006:
        return dict(info, reason="static_or_neutral")
    if np.percentile(np.linalg.norm(motion[valid], axis=-1), 90) < .20:
        return dict(info, reason="no_displacement")
    # Compare costs on identical valid pixels. A few changing highlights must not dominate the image.
    cell = y * 6 // curr.shape[0] * 8 + x * 8 // curr.shape[1]
    n = np.bincount(cell[valid], minlength=48)
    a = np.bincount(cell[valid], weights=zero[valid], minlength=48)
    b = np.bincount(cell[valid], weights=error[valid], minlength=48)
    active = (n >= 16) & (a > n * white * .006)
    info.update(active_tiles=int(active.sum()), ratio=cost / base,
                tile_win_fraction=float(np.mean(b[active] < a[active] * .95)) if active.any() else 0.)
    if info["active_tiles"] < 4:
        return dict(info, reason="localized_change_only")
    return info


def _summarize(option, pairs):
    measured = [p for p in pairs if "reason" not in p]
    n = len(measured)
    reasons = sorted({p["reason"] for p in pairs if "reason" in p})
    wins = sum(p["ratio"] < .90 and p["tile_win_fraction"] >= .55 for p in measured)
    ratio = float(np.median([p["ratio"] for p in measured])) if n else None
    score = (max(0., 1 - ratio) * wins / n) if n else 0.
    if n < MIN_PAIRS:
        status = "insufficient"
        reasons.append("need_more_active_pairs")
    elif ratio > .85 or wins / n < .75:
        status = "rejected"
        reasons.append("weak_or_inconsistent_gain")
    else:
        status = "pass"
    return {"decode": option, "status": status, "reasons": reasons, "pairs_measured": n, "wins": wins,
            "ratio": ratio, "score": score, "pairs": pairs}


def _rank(item):
    return (item["status"] == "pass", item["score"], item["pairs_measured"],
            -item["ratio"] if item["ratio"] is not None else -math.inf)


def _depth_evidence(t, color, image):
    x, y = _grid(*image.shape)
    z = sample_guide(t, color, x, y)[..., 0]
    finite = np.isfinite(z)
    unit = finite & (z >= 0) & (z <= 1)
    result = {"valid_fraction": float(unit.mean()), "reversed": t.get("reversed", UNKNOWN)}
    if int(unit.sum()) < MIN_POINTS:
        return dict(result, status="insufficient", reason="insufficient_normalized_depth")
    if unit.mean() < .9:
        return dict(result, status="rejected", reason="out_of_range_samples")
    lo, hi = np.percentile(z[unit], [1, 99])
    result["p01_p99"] = [float(lo), float(hi)]
    if hi - lo < 1e-6:
        return dict(result, status="rejected", reason="flat_or_cleared")
    # Estimate whether the strongest depth steps coincide with visible edges.
    c = image[y, x]
    valid = unit[:, 1:] & unit[:, :-1]
    dz = abs(np.diff(z, axis=1))[valid]
    dc = abs(np.diff(c, axis=1))[valid]
    edges = (dz > 0) & (dz >= np.percentile(dz, 95)) if dz.size else []
    lift = (float(dc[edges].mean()) / max(float(dc.mean()), 1e-8)) if np.count_nonzero(edges) >= 16 else None
    return dict(result, edge_lift=lift, status="candidate", reason="range_and_edge_evidence_only")


def _frame_identity(f):
    keys = ("session", "api", "stream", "view", "frame")
    if f["schema"] == REPLAY:
        keys += ("source_ns",)
    return _digest([f[k] for k in keys])


def _boundary(prev, curr, prev_color, color):
    if curr["reset"]:
        return "reset"
    if curr["frame"] != prev["frame"] + 1:
        return "non_adjacent"
    if color.get("role") in ("history", "previous-color"):
        return "history_color"
    if color.get("id") and any(out.get("id") == color["id"] and out.get("mip") == color.get("mip")
                               for out in prev.get("outputs", [])):
        return "possible_previous_output_as_color"
    for k in ("source_ns", "qpc"):
        if k in prev and k in curr and curr[k] <= prev[k]:
            return "non_monotonic_time"
    if any(prev.get(k) != curr.get(k) for k in ("encoding", "output_epoch", "source_generation", "qpc_frequency")):
        return "source_change"
    if any(prev_color.get(k) != color.get(k) for k in ("width", "height", "x", "y", "rect")):
        return "crop_change"
    if curr["schema"] == REPLAY and (prev["jitter"] is None or curr["jitter"] is None):
        return "missing_native_jitter"
    return None


def _inventory(frames):
    groups = defaultdict(list)
    issues = []
    for f in frames:
        stream = [f[k] for k in ("api", "session", "stream", "view")]
        reason = None
        if f["schema"] != REPLAY and UNKNOWN in stream[:3]:
            reason = "missing_session_api_or_stream"
        elif not _colors(f):
            reason = "no_color"
        if reason:
            issues.append({"frame": f["frame"], "reason": reason})
            continue
        for color in _colors(f):
            key = _key([*stream, _binding(f, color)])
            groups[key].append((f, color))
    return groups, issues


def _scan(groups, issues, frozen, layers=None):
    samples, depths = {}, []
    for observations in groups.values():
        by_frame = defaultdict(list)
        for f, color in observations:
            by_frame[f["frame"]].append((f, color))
        previous = None
        for frame, choices in sorted(by_frame.items()):
            if len(choices) != 1:
                issues.append(dict(frame=frame, reason="ambiguous_color_pass", count=len(choices)))
                previous = None
                continue
            f, color = choices[0]
            image, content = _luma(color)
            candidates = defaultdict(list)
            for t in f["candidates"]:
                if t["kind"] == "depth":
                    depths.append({"frame": frame, "color": _binding(f, color), "binding": _binding(f, t),
                                   **_depth_evidence(t, color, image)})
                if t["kind"] == "motion":
                    match = _track_key(f, color, t)
                    candidates[_key(match)].append(t)
                    if ("_ue4" in f and f["_ue4"]["adjacent"] and color.get("binding") == "cs.srv.1"
                            and t.get("binding") == "cs.srv.3"):
                        match.update(depth=_binding(f, f["_ue4"]["depth"]), source="depth_and_view",
                                     render_size=f["_ue4"]["size"], **f["_ue4"].get("taau", {}))
                        history = f["_ue4"].get("history")
                        if history:
                            match.update(profile=FIVE_TAP_PROFILE, history=_binding(f, history), output_binding="cs.uav.0")
                        candidates[_key(match)].append(dict(t, _camera=FILTER_CAMERA if history else CAMERA))
            if not candidates:
                issues.append(dict(frame=frame, reason="no_motion"))
            for match, textures in candidates.items():
                if frozen is not None and match not in frozen:
                    continue
                track = samples.setdefault(match, {"pairs": defaultdict(list), "frames": set(), "content": set(),
                                                   "seen": set(), "issues": [], "observations": []})
                if len(textures) != 1:
                    track["issues"].append(dict(frame=frame, reason="ambiguous_motion_binding"))
                    continue
                t = textures[0]
                if previous is None:
                    continue
                old, prev_color, prior, prev_content = previous
                reason = _boundary(old, f, prev_color, color)
                if t.get("_camera") and ("_ue4" not in old or old["_ue4"]["size"] != f["_ue4"]["size"]
                                          or ("history" in old["_ue4"]) != ("history" in f["_ue4"])
                                          or old["_ue4"].get("taau") != f["_ue4"].get("taau")):
                    reason = "missing_matching_camera"
                if reason:
                    track["issues"].append(dict(frame=frame, reason=reason))
                    continue
                sample = _frame_identity(f)
                track["frames"].update((_frame_identity(old), sample))
                track["content"].update((prev_content, content))
                if (prev_content, content) in track["seen"]:
                    track["issues"].append(dict(frame=frame, reason="duplicate_color_pair"))
                    continue
                track["seen"].add((prev_content, content))
                x, y = _grid(*image.shape)
                raw = None if t.get("_camera") else sample_guide(
                    t, color, x, y, f["jitter"] if f["schema"] == REPLAY else None)
                options = list(_scales(t, color))
                if frozen is not None:
                    target = frozen[match]["decode"]
                    if target not in options:
                        track["issues"].append(dict(frame=frame, reason="decode_contract_changed"))
                        continue
                    options = [target]
                track["observations"].append((old, prev_color, f, color, t))
                for option in options:
                    delta = _decode(raw, option, old, f)
                    if layers and layers.frame == frame and option["encoding"] == "declared":
                        layers.motion(prior, image, x, y, delta, dict(match=json.loads(match), decode=option))
                    stats = _measure(prior, image, x, y, delta)
                    if option in CAMERA_DECODES:
                        movement = np.linalg.norm(f["_ue4"]["field"], axis=-1)
                        physical = movement[np.isfinite(movement)]
                        if physical.size:
                            stats["camera_p90_px"] = float(np.percentile(physical, 90))
                            if stats["camera_p90_px"] < .20:
                                stats["reason"] = "no_camera_motion_before_jitter"
                    track["pairs"][_key(option)].append(dict(frame=frame, previous=old["frame"], sample=sample, **stats))
            previous = (f, color, image, content)
    return samples, depths


def _versus(prev, curr, x, y, primary, other):
    a, va = bilinear(prev, x + primary[..., 0], y + primary[..., 1])
    b, vb = bilinear(prev, x + other[..., 0], y + other[..., 1])
    mask = va & vb & (np.linalg.norm(primary - other, axis=-1) > .25)
    if mask.sum() < MIN_POINTS:
        return None
    values = curr[y, x][mask]
    a_cost, b_cost = (float(abs(t[mask] - values).mean()) for t in (a, b))
    return {"points": int(mask.sum()), "current_mae": a_cost, "alternative_mae": b_cost,
            "relative_gain": (b_cost - a_cost) / max(b_cost, a_cost, 1e-8)}


def _preview(path, prev, curr, x, y, delta):
    projected, ok = bilinear(prev, x + delta[..., 0], y + delta[..., 1])
    prior, now = prev[y, x], curr[y, x]
    white = max(float(np.percentile(abs(now), 99)), 1e-6)
    amplitude = max(float(np.percentile(abs(delta[ok]), 95)), 1.) if ok.any() else 1.
    vector = np.zeros((*x.shape, 3), np.float32)
    vector[..., :2] = np.nan_to_num(delta / amplitude) * .5 + .5
    vector[..., 2] = .5
    panels = [
        ("Previous", prior / white), ("Current", now / white), ("Projected", projected / white),
        ("Zero error x4", 4 * abs(prior - now) / white),
        ("Warp error x4", 4 * abs(projected - now) / white), ("Motion RG", vector),
    ]
    w, h = 320, max(48, min(480, round(320 * now.shape[0] / now.shape[1])))
    canvas = Image.new("RGB", (3 * w, 2 * (h + 24)), "#171b23")
    draw = ImageDraw.Draw(canvas)
    for i, (title, values) in enumerate(panels):
        u, v = w * (i % 3), (h + 24) * (i // 3)
        draw.text((u + 6, v + 5), title, fill="white")
        rgb = np.asarray(np.clip(values * 255, 0, 255), np.uint8)
        if rgb.ndim == 2:
            rgb = np.repeat(rgb[..., None], 3, axis=-1)
        if i in (2, 4, 5):
            rgb[~ok] = (160, 0, 128)
        canvas.paste(Image.fromarray(rgb).resize((w, h), Image.Resampling.NEAREST), (u, v + 24))
    canvas.save(path)


def _audit(best, observations, preview, layers=None):
    """Use different displacements on identical pixels to expose timing and direction ambiguity."""
    controls = defaultdict(list)
    option = best["decode"]
    best["preview"] = None
    active = {p["sample"] for p in best["pairs"] if "reason" not in p}
    for old, old_color, f, color, t in observations:
        if _frame_identity(f) not in active or option not in _scales(t, color):
            continue
        prev, _ = _luma(old_color)
        curr, _ = _luma(color)
        x, y = _grid(*curr.shape)
        raw = None if option in CAMERA_DECODES else sample_guide(
            t, color, x, y, f["jitter"] if f["schema"] == REPLAY else None)
        delta = _decode(raw, option, old, f)
        offset = old["_ue4"]["jitter"] - f["_ue4"]["jitter"] if option in CAMERA_DECODES else 0
        if layers and layers.frame == f["frame"] and option["encoding"] != "declared":
            layers.motion(prev, curr, x, y, delta, dict(match=best["match"], decode=option, inferred=True))
        if preview and not best["preview"] and np.isfinite(delta).all(-1).sum() >= MIN_POINTS:
            _preview(preview, prev, curr, x, y, delta)
            best["preview"] = {"file": preview.name, "frame": f["frame"]}
        for name, sign in (("opposite", (-1, -1)), ("flip_x", (-1, 1)), ("flip_y", (1, -1))):
            control = _versus(prev, curr, x, y, delta, (delta - offset) * np.array(sign, np.float32) + offset)
            if control:
                controls[name].append(dict(frame=f["frame"], **control))
        prior = [u for u in old["candidates"] if u["kind"] == "motion" and _binding(old, u) == _binding(f, t)]
        if option in CAMERA_DECODES:
            for name, other in (("previous_motion", old["_ue4"]["field"] + offset), ("jitter_only", offset),
                                ("no_raster_offset", delta - offset), ("opposite_raster_offset", delta - 2 * offset)):
                control = _versus(prev, curr, x, y, delta, other)
                if control:
                    controls[name].append(dict(frame=f["frame"], **control))
            if option == FILTER_CAMERA:
                # Previous output should follow the earlier unjittered transform. A second
                # current-frame image or a static placeholder cannot validate the history role.
                older, _ = _luma(old["_ue4"]["history"])
                history, _ = _luma(f["_ue4"]["history"])
                control = _versus(older, history, x, y, old["_ue4"]["field"], f["_ue4"]["field"])
                if control:
                    controls["history_lag"].append(dict(frame=f["frame"], **control))
        elif len(prior) == 1 and option["jittered"] is not True:
            raw_lag = sample_guide(prior[0], old_color, x, y, old["jitter"] if f["schema"] == REPLAY else None)
            lag = _versus(prev, curr, x, y, delta, _decode(raw_lag, option, old, f))
            if lag:
                controls["previous_motion"].append(dict(frame=f["frame"], **lag))
        for depth in (d for d in f["candidates"] if d["kind"] == "depth"):
            binding = _binding(f, depth)
            other = [u for u in old["candidates"] if u["kind"] == "depth" and _binding(old, u) == binding]
            if len(other) != 1:
                continue
            jitter = f["jitter"] if f["schema"] == REPLAY else None
            old_jitter = old["jitter"] if old["schema"] == REPLAY else None
            z = f["_ue4"]["predicted_z"] if option in CAMERA_DECODES else sample_guide(depth, color, x, y, jitter)[..., 0]
            unwarped = sample_guide(other[0], old_color, x, y, old_jitter)[..., 0]
            valid_delta = np.isfinite(delta).all(axis=-1)
            safe = np.where(valid_delta[..., None], delta, 0)
            warped = sample_guide(other[0], old_color, x + safe[..., 0], y + safe[..., 1], old_jitter)[..., 0]
            valid = valid_delta.copy()
            for plane in (z, unwarped, warped):
                valid &= (plane >= 0) & (plane <= 1)
            if valid.sum() >= MIN_POINTS:
                zero = float(abs(z[valid] - unwarped[valid]).mean())
                moved = float(abs(z[valid] - warped[valid]).mean())
                controls["depth"].append(dict(frame=f["frame"], binding=binding, points=int(valid.sum()),
                                              zero_mae=zero, warp_mae=moved, ratio=moved / zero if zero > 1e-8 else None))
    best["controls"] = dict(controls)
    extra = ("no_raster_offset", "opposite_raster_offset", "history_lag") if option == FILTER_CAMERA else ()
    for name in ("opposite", "previous_motion", "flip_x", "flip_y", "jitter_only", *extra):
        if name == "jitter_only" and option not in CAMERA_DECODES:
            continue
        trials = controls.get(name, [])
        if len(trials) < MIN_PAIRS:
            best[name] = "indistinguishable_or_missing"
            if option == FILTER_CAMERA and name in ("previous_motion", "jitter_only", *extra):
                best["status"] = "insufficient"
                best["reasons"].append(f"insufficient_{name}_evidence")
            continue
        gain = float(np.median([row["relative_gain"] for row in trials]))
        best[name] = {"median_gain": gain, "pairs": len(trials)}
        if name in ("opposite", "previous_motion", "jitter_only", *extra) and gain < .05 and best["status"] == "pass":
            best["status"] = "insufficient"
            best["reasons"].append(f"cannot_beat_{name}")
    best["resolved_axes"] = [axis for axis in "xy" if isinstance(best[f"flip_{axis}"], dict)
                             and best[f"flip_{axis}"]["median_gain"] >= .05]


def _cb_hints(frames):
    """Bounded, structural hints only. A plausible float layout does not identify a shader variable."""
    groups = defaultdict(list)
    for f in frames:
        for cb in f.get("constant_buffers", []):
            size = cb["size"]
            if (type(size) is not int or not 0 < size <= 65536 or size % 4
                    or Path(cb["file"]).stat().st_size != size):
                raise ValueError("invalid constant buffer slice")
            key = [f.get(k, UNKNOWN) for k in ("api", "session", "stream", "view", "stage", "shader")]
            key += [cb["slot"], cb.get("offset", 0), size]
            groups[_key(key)].append((f["frame"], cb["file"]))
    hints = []
    for key, rows in groups.items():
        ids = [i for i, _ in rows]
        if len(rows) < 3 or len(set(ids)) != len(ids) or not np.all(np.diff(ids) == 1):
            continue
        *_, stage, shader, slot, start, _ = json.loads(key)
        # CBs also contain integer flags and padding. Filter signaling NaN bit patterns before float conversion.
        values = np.stack([np.fromfile(p, "<f4") for _, p in rows])
        values[~np.isfinite(values)] = np.nan
        values = values.astype(np.float64)
        small = (np.abs(values) <= .75).all(0) & (values.min(0) < -1e-5) & (values.max(0) > 1e-5)
        pairs = np.flatnonzero(small[:-1] & small[1:])
        jitter = [dict(offset=int(start + i * 4), first_values=values[:4, i:i+2].tolist()) for i in pairs[:8]]
        projection = []
        for i in range(0, values.shape[1] - 15, 4):
            m = values[:, i:i+16].reshape(-1, 4, 4)
            if (np.isfinite(m).all() and (np.abs(m) < 1e6).all() and (abs(m[:, 3, 3]) < 1e-5).all()
                    and ((abs(abs(m[:, 2, 3]) - 1) < .001) | (abs(abs(m[:, 3, 2]) - 1) < .001)).all()
                    and (abs(np.linalg.det(m)) > 1e-9).all()):
                projection.append(int(start + i * 4))
        hints.append(dict(stage=stage, shader=shader, slot=slot, frames=len(rows), status="unverified",
                          possible_jitter_xy=jitter, possible_projection_offsets=projection[:8]))
    return hints


def _read_rules(path):
    doc = json.loads(path.read_text(encoding="utf-8"))
    if doc["schema"] != RULES or not doc["rules"]:
        raise ValueError("expected a nonempty frozen Scene Feed shortlist")
    rules = {}
    for rule in doc["rules"]:
        key = _key(rule["match"])
        if key in rules or len(set(rule["training_colors"])) < 2 or len(set(rule["training_identities"])) < 3:
            raise ValueError("duplicate rule or missing training provenance")
        for digest in [*rule["training_colors"], *rule["training_identities"]]:
            if not isinstance(digest, str) or len(digest) != 64 or len(bytes.fromhex(digest)) != 32:
                raise ValueError("invalid training digest")
        rules[key] = rule
    return rules


def _bindings_known(match):
    for k in ("color", "motion"):
        resource = match[k]
        if resource["binding"] in (None, "", UNKNOWN):
            return False
        if match["schema"] != REPLAY and (resource["shader"] in (None, "", UNKNOWN, "0x00000000", 0)
                                          or resource["stage"] in (None, "", UNKNOWN)):
            return False
    return True


def _describe(f):
    info = {k: f.get(k, UNKNOWN) for k in ("api", "session", "stream", "view", "frame", "pass", "source_ns",
                                          "qpc", "qpc_frequency", "shader", "stage", "reset", "encoding")}
    info["jitter_px"] = f["jitter"] if f["jitter"] is not None else UNKNOWN
    if f["reset"] is None:
        info["reset"] = UNKNOWN
    info["camera"] = UNKNOWN
    camera = f.get("camera")
    if isinstance(camera, dict):
        for name in ("view", "projection", "view_projection", "clip_to_previous_clip"):
            if name not in camera:
                continue
            matrix = np.asarray(camera[name], np.float64)
            if matrix.size != 16 or not np.isfinite(matrix).all():
                raise ValueError("expected finite 4x4 camera matrix")
            if info["camera"] == UNKNOWN:
                info["camera"] = {}
            info["camera"][name] = {"source": "declared", "rank": int(np.linalg.matrix_rank(matrix.reshape(4, 4)))}
    info["color_role"] = "declared" if f["color"] else "unconfirmed_candidates"
    info["textures"] = [{k: t[k] for k in ("kind", "role", "binding", "source", "id", "format", "width",
                                            "height", "source_width", "source_height", "x", "y") if k in t}
                        for t in ([f["color"]] if f["color"] else []) + f["candidates"]]
    return info


def analyze(path, out, rules_path=None, layer_frame=None):
    """Write discovery or independent-validation receipts. Never enable a runtime input."""
    out.mkdir(parents=True, exist_ok=True)
    path = Path(path)
    layers = Layers(out, layer_frame) if layer_frame is not None else None
    census = path / CENSUS_FILE if path.is_dir() else path
    if census.name.lower() == CENSUS_FILE and census.is_file():
        if rules_path:
            raise ValueError("Census samples do not contain Nexus frozen dispatch bindings")
        report = analyze_census(census.parent, layers)
        _write(out / "report.json", report)
        return report
    frames = load_frames(path)
    if layers:
        layers.capture(frames)
    temporal = assess_temporal_passes(frames)
    for row in temporal:
        _attach_camera(frames[row["manifest_index"]], row)
    frozen = _read_rules(rules_path) if rules_path else None
    groups, issues = _inventory(frames)
    samples, depths = _scan(groups, issues, frozen, layers)
    dash, source = load_analyzer()
    census = dict(source=source, scope="observed_ue4_dispatches_only", status="unavailable",
                  reason=source.get("reason", "no_matching_camera_window"))
    if dash is not None:
        census.update(min_moving_pairs=dash.MIN_MOVING_FRAMES, min_photo_samples=dash.PHOTO_MIN_SAMPLES,
                      matrix_input="b1.c122_in_crop_space_plus_previous_minus_current_b1.c126",
                      velocity_input="decoded_current_to_previous_crop_pixels_with_raster_delta",
                      unobserved=["full_pass_list", "first_read_vs_present", "main_view", "dynamic_objects"])
    entries, rules = [], []
    if frozen is not None:
        for key in frozen.keys() - samples.keys():
            issues.append(dict(match=json.loads(key), reason="no_matching_binding"))
    for match, track in samples.items():
        options = sorted((_summarize(json.loads(key), pairs) for key, pairs in track["pairs"].items()),
                         key=_rank, reverse=True)
        entry = {"match": json.loads(match), "issues": track["issues"], "status": "insufficient",
                 "reasons": ["no_usable_pair"]}
        if not options:
            entries.append(entry)
            continue
        best = options[0]
        entry.update(best)
        entry["alternatives"] = [{k: v for k, v in opt.items() if k != "pairs"} for opt in options[1:4]]
        if frozen is not None:
            rule = frozen[match]
            overlap = track["content"].intersection(rule["training_colors"])
            same_ids = track["frames"].intersection(rule["training_identities"])
            entry["independent"] = not overlap and not same_ids
            if not entry["independent"]:
                entry["status"] = "rejected"
                entry["reasons"].append("training_samples_reused")
        if entry["status"] == "pass":
            _audit(entry, track["observations"], out / f"guide-{len(entries)}.png" if len(entries) < 8 else None, layers)
        if entry["status"] == "pass" and not _bindings_known(entry["match"]):
            entry["status"] = "insufficient"
            entry["reasons"].append("missing_stable_binding")
        if entry["status"] == "pass":
            n = entry["pairs_measured"]
            entry["window"] = "short_window" if n < LONG_WINDOW else "long_window"
            if frozen is None:
                entry["status"] = "candidate"
                rules.append(dict(match=entry["match"], decode=entry["decode"], training_colors=sorted(track["content"]),
                                  training_identities=sorted(track["frames"])))
            elif n < LONG_WINDOW:
                entry["status"] = "insufficient"
                entry["reasons"].append("need_longer_independent_window")
            elif entry["decode"]["encoding"] != "declared" and not isinstance(entry["previous_motion"], dict):
                entry["status"] = "insufficient"
                entry["reasons"].append("timing_not_distinguishable")
            elif entry["decode"] in CAMERA_DECODES and not isinstance(entry["jitter_only"], dict):
                entry["status"] = "insufficient"
                entry["reasons"].append("camera_not_distinguishable_from_jitter")
            elif entry["ratio"] > .72 or entry["wins"] / n < .75:
                entry["status"] = "insufficient"
                entry["reasons"].append("weak_long_window_gain")
        if dash is not None and entry["decode"] in CAMERA_DECODES:
            entry["dash"] = audit_camera(dash, entry, track["observations"])
            if entry["dash"]["status"] == "measured":
                census["status"] = "measured"
                census.pop("reason", None)
            elif census["status"] == "unavailable":
                census["reason"] = entry["dash"].get("reason", census["reason"])
        entries.append(entry)
    entries.sort(key=lambda e: (e["status"] in ("candidate", "pass"), e.get("score", 0)), reverse=True)
    outcomes = {e["status"] for e in entries}
    status = next((s for s in ("pass", "candidate", "insufficient", "rejected") if s in outcomes), "insufficient")
    report = dict(schema=REPORT, mode="replay" if frozen is not None else "discovery", status=status,
                  scope="motion_reprojection_only", direction="current_to_previous_color_pixels",
                  thresholds=dict(min_points=MIN_POINTS, min_pairs=MIN_PAIRS, long_window=LONG_WINDOW),
                  frames=[_describe(f) for f in frames], issues=issues, motion=entries, depth=depths,
                  constant_buffers=_cb_hints(frames), temporal_passes=temporal, dash=census)
    if layers:
        report["layers"] = layers.report()
    if frozen is None:
        _write(out / "rules.json", dict(schema=RULES, rules=rules))
    _write(out / "report.json", report)
    return report


def _write(path, obj):
    path.write_text(json.dumps(obj, indent=2, allow_nan=False) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path, help="capture directory, JSON manifest or JSONL")
    parser.add_argument("--out", type=Path, required=True, help="separate output directory")
    parser.add_argument("--rules", type=Path, help="evaluate frozen rules on disjoint samples without refitting")
    parser.add_argument("--layers", type=int, metavar="FRAME", help="preview saved planes for one source frame number")
    args = parser.parse_args()
    if args.out.resolve() in (args.capture.resolve(), args.capture.resolve().parent):
        parser.error("use an output directory separate from the capture")
    try:
        report = analyze(args.capture, args.out, args.rules, args.layers)
    except (OSError, KeyError, ValueError, TypeError, IndexError, OverflowError) as exc:
        print(f"Scene Feed input error: {exc}", file=sys.stderr)
        if args.out.is_dir():
            _write(args.out / "report.json", dict(schema=REPORT, status="invalid", error=str(exc)))
        return 2
    if args.layers is not None:
        print(f"frame {args.layers}: {report['layers']['saved']} saved layer previews")
    if report["mode"] == "census":
        session = report["sessions"][0]
        print(f"census: {report['status']}, {session['verdict']['overall']}, "
              f"{session['bursts']['complete']} complete bursts, {session['dumps']['ok']} readable dumps")
        return 0 if report["status"] == "analyzed" else 2
    print(f"{report['mode']}: {report['status']}, {len(report['frames'])} observations, "
          f"{len(report['motion'])} motion bindings, {len(report['depth'])} depth observations")
    return 0 if not args.rules or report["status"] == "pass" else 1


if __name__ == "__main__":
    sys.exit(main())
