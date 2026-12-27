"""Read bounded Scene Feed captures and native Upscaled replay bursts."""

from __future__ import annotations

import json
from pathlib import Path

import numpy as np


SCHEMA = "scene-feed/1"
REPLAY = "nr-nexus-upscaled-replay-v1"

# DXGI storage layouts. Typeless depth names are only meaningful on the depth path.
_FORMATS = {
    2: ("R32G32B32A32_FLOAT", "<f4", 4),
    10: ("R16G16B16A16_FLOAT", "<f2", 4),
    11: ("R16G16B16A16_UNORM", "<u2", 4),
    13: ("R16G16B16A16_SNORM", "<i2", 4),
    16: ("R32G32_FLOAT", "<f4", 2),
    19: ("R32G8X24_TYPELESS", "<f4", 2),
    20: ("D32_FLOAT_S8X24_UINT", "<f4", 2),
    21: ("R32_FLOAT_X8X24_TYPELESS", "<f4", 2),
    24: ("R10G10B10A2_UNORM", "<u4", 1),
    26: ("R11G11B10_FLOAT", "<u4", 1),
    28: ("R8G8B8A8_UNORM", "u1", 4),
    29: ("R8G8B8A8_UNORM_SRGB", "u1", 4),
    31: ("R8G8B8A8_SNORM", "i1", 4),
    34: ("R16G16_FLOAT", "<f2", 2),
    35: ("R16G16_UNORM", "<u2", 2),
    37: ("R16G16_SNORM", "<i2", 2),
    39: ("R32_TYPELESS", "<f4", 1),
    40: ("D32_FLOAT", "<f4", 1),
    41: ("R32_FLOAT", "<f4", 1),
    44: ("R24G8_TYPELESS", "<u4", 1),
    45: ("D24_UNORM_S8_UINT", "<u4", 1),
    46: ("R24_UNORM_X8_TYPELESS", "<u4", 1),
    49: ("R8G8_UNORM", "u1", 2),
    51: ("R8G8_SNORM", "i1", 2),
    54: ("R16_FLOAT", "<f2", 1),
    55: ("D16_UNORM", "<u2", 1),
    56: ("R16_UNORM", "<u2", 1),
    61: ("R8_UNORM", "u1", 1),
    87: ("B8G8R8A8_UNORM", "u1", 4),
    91: ("B8G8R8A8_UNORM_SRGB", "u1", 4),
}
_BY_NAME = {v[0]: k for k, v in _FORMATS.items()}


def format_id(value):
    if isinstance(value, str):
        value = value.upper().removeprefix("DXGI_FORMAT_")
        value = int(value) if value.isdecimal() else _BY_NAME.get(value, value)
    if type(value) is not int or value not in _FORMATS:
        raise ValueError(f"unsupported texture format {value!r}")
    return value


def _integer(value, minimum=0):
    if type(value) is not int or value < minimum:
        raise ValueError(f"expected integer >= {minimum}, got {value!r}")
    return value


def _capture_path(root, name):
    if not isinstance(name, str) or not name or Path(name).anchor or ":" in name:
        raise ValueError("capture file must be relative")
    path = (root / name).resolve()
    if not path.is_relative_to(root) or not path.is_file():
        raise ValueError(f"missing or outside capture directory: {name}")
    return str(path)


def _unique_dict(pairs):
    obj = {}
    for k, v in pairs:
        if not k or k in obj:
            raise ValueError(f"empty or duplicate metadata key {k!r}")
        obj[k] = v
    return obj


def _upscaled(directory):
    count = len(list(directory.glob("frame-*.meta")))
    frames = []
    for i in range(count):
        prefix = f"frame-{i}"
        meta = Path(_capture_path(directory, prefix + ".meta")).read_text(encoding="utf-8")
        data = _unique_dict(line.split("=", 1) for line in meta.splitlines())
        if (data["schema"] != REPLAY or int(data["index"]) != i or int(data["frames_requested"]) != count
                or data["complete"] != "1" or data["C"] != "null"
                or data["has_jitter"] not in ("0", "1") or data["reset"] not in ("0", "1")):
            raise ValueError(f"incomplete or unsupported replay frame {i}")
        f = {k: _integer(int(data[k])) for k in (
            "source", "source_generation", "sequence", "source_ns", "output", "output_epoch", "encoding",
            "recording", "recording_generation", "input_width", "input_height", "output_width", "output_height",
            "create_flags")}
        if not all(f[k] for k in ("source", "source_generation", "sequence", "source_ns", "recording",
                                  "input_width", "input_height", "output_width", "output_height")):
            raise ValueError("missing replay identity or dimensions")
        if frames and (f["source_ns"] <= frames[-1]["source_ns"] or f["sequence"] != frames[-1]["sequence"] + 1
                       or any(f[k] != frames[-1][k] for k in ("source", "source_generation", "output", "output_epoch"))):
            raise ValueError("discontinuous replay source")
        sequence = f["sequence"]
        f.update(schema=REPLAY, api="d3d12", frame=sequence, reset=data["reset"] == "1",
                 stream=f"{f['source']}/{f['source_generation']}", view=f"{f['output']}/{f['output_epoch']}",
                 session="unknown", candidates=[], jitter=None, camera=None)
        extent = [f["output_width"], f["output_height"]]
        if data["has_jitter"] == "1":
            f["jitter"] = [float(data["jitter_" + a]) * size / f["input_" + dim]
                           for a, dim, size in zip("xy", ("width", "height"), extent)]
            if not np.isfinite(f["jitter"]).all():
                raise ValueError("nonfinite replay jitter")
        for key, kind, role in (("S", "color", "upscaled"), ("M", "motion", "native-motion"),
                                ("D", "depth", "reference-depth")):
            if data[key] == "null" and key != "S":
                continue
            if data[key] != f"{prefix}.{key}.raw":
                raise ValueError("foreign replay plane")
            rect = [int(v) for v in data[kind + "_rect"].split(",")]
            if len(rect) != 4 or min(rect[:2]) < 0 or min(rect[2:]) <= 0:
                raise ValueError("invalid replay rectangle")
            t = dict(kind=kind, role=role, source="upscaled-replay", stage="upscaled", binding=key,
                     frame=sequence, file=_capture_path(directory, data[key]), rect=rect,
                     width=int(data[key + ".width"]), height=int(data[key + ".height"]),
                     row_pitch=int(data[key + ".row_bytes"]), format=int(data[key + ".dxgi"]))
            if key + ".footprint_dxgi" in data:
                t["footprint_format"] = int(data[key + ".footprint_dxgi"])
                if key != "D" or t["format"] not in (19, 20, 21) or t["footprint_format"] not in (39, 41):
                    raise ValueError("invalid depth footprint")
            if key == "S":
                if rect != [0, 0, *extent] or [t["width"], t["height"]] != extent:
                    raise ValueError("expected compact replay color")
                f["color"] = t
                continue
            if key == "M":
                scale = [float(data["motion_scale_" + a]) * size / grid
                         for a, size, grid in zip("xy", extent, rect[2:])]
                if not np.isfinite(scale).all() or not all(scale):
                    raise ValueError("invalid replay motion scale")
                t.update(previous_frame=sequence - 1, motion_scale=scale, jittered=bool(f["create_flags"] & 4))
            else:
                t["reversed"] = bool(f["create_flags"] & 8)
            f["candidates"].append(t)
        frames.append(f)
    return frames


def load_frames(path: Path) -> list[dict]:
    """Load a capture directory, manifest, JSONL or per-pass JSON. File names never supply frame IDs."""
    path = Path(path).resolve()
    if path.is_dir() and (path / "frame-0.meta").is_file():
        return _upscaled(path)
    root = path if path.is_dir() else path.parent
    if path.is_dir() and (path / "manifest.json").is_file():
        path = path / "manifest.json"
    files = sorted([*path.glob("*.json"), *path.glob("*.jsonl")]) if path.is_dir() else [path]
    frames = []
    for file in files:
        raw = file.read_text(encoding="utf-8-sig")
        lines = raw.splitlines() if file.suffix == ".jsonl" else [raw]
        for line in lines:
            doc = json.loads(line, object_pairs_hook=_unique_dict)
            if not isinstance(doc, dict) or doc.get("schema") != SCHEMA:
                if path.is_dir():
                    continue
                raise ValueError(f"expected {SCHEMA} in {file.name}")
            rows = doc.pop("frames", None)
            rows = [doc] if rows is None else [dict(doc, **entry) for entry in rows]
            for f in rows:
                if f.get("schema") != SCHEMA:
                    raise ValueError("mixed capture schemas")
                _integer(f["frame"])
                for field in ("inputs", "outputs", "constant_buffers", "candidates"):
                    entries = f.get(field, [])
                    if not isinstance(entries, list) or any(not isinstance(item, dict) for item in entries):
                        raise ValueError(f"expected an array of objects for {field}")
                for k in ("session", "stream", "api", "view"):
                    value = f.get(k)
                    if value is not None and type(value) not in (str, int):
                        raise ValueError(f"invalid {k}")
                    f[k] = str(value) if value not in (None, "") else "unknown"
                f.setdefault("color", None)
                f.setdefault("reset", None)
                f.setdefault("jitter", None)
                f.setdefault("camera", None)
                f.setdefault("candidates", [])
                if f["reset"] is not None and type(f["reset"]) is not bool:
                    raise ValueError("reset must be boolean")
                if f["jitter"] is not None:
                    jitter = np.asarray(f["jitter"], dtype=float)
                    if jitter.shape != (2,) or not np.isfinite(jitter).all():
                        raise ValueError("expected finite xy jitter")
                    f["jitter"] = jitter.tolist()
                textures = ([f["color"]] if f["color"] is not None else []) + f["candidates"]
                if f["color"] is not None and f["color"]["kind"] != "color":
                    raise ValueError("declared color must be a color texture")
                for item in textures:
                    _integer(item["frame"])
                    if "inputs" in f and item.get("source") == "d3d11.srv":
                        matches = [v for v in f["inputs"] if v.get("binding") == item.get("binding")]
                        if (len(matches) != 1
                                or any(matches[0].get(k) != item.get(k) for k in
                                       ("id", "mip", "slot", "kind", "format", "storage_format", "depth_stencil"))
                                or any(matches[0].get(k) != item.get("source_" + k, item[k])
                                       for k in ("width", "height"))):
                            raise ValueError("candidate conflicts with recorded input binding")
                    if "previous_frame" in item and _integer(item["previous_frame"]) != f["frame"] - 1:
                        raise ValueError("motion does not reference adjacent frame")
                    for flag in ("jittered", "reversed"):
                        if item.get(flag) is not None and type(item[flag]) is not bool:
                            raise ValueError(f"invalid {flag} flag")
                for item in [*textures, *f.get("constant_buffers", [])]:
                    item["file"] = _capture_path(root, item["file"])
                    for k in ("session", "stream", "api", "view", "frame", "pass", "stage", "shader"):
                        if k in item and k in f and item[k] != f[k] and str(item[k]) != str(f[k]):
                            raise ValueError(f"same-pass {k} mismatch at frame {f['frame']}")
                frames.append(f)
    if not frames:
        raise ValueError("no Scene Feed frames found")
    return sorted(frames, key=lambda x: (x["session"], x["stream"], x["view"], x["frame"]))


def read_texture(texture: dict) -> np.ndarray:
    """Decode a validated little-endian capture into HxWxC float32, preserving transfer and invalid values."""
    w, h = (_integer(texture[k], 1) for k in ("width", "height"))
    fmt = format_id(texture.get("footprint_format", texture["format"]))
    if fmt in (19, 39, 44) and texture.get("kind") != "depth":
        raise ValueError("typeless resource needs an explicit typed view")
    _, dtype, channels = _FORMATS[fmt]
    pixel = np.dtype(dtype).itemsize * channels
    pitch = _integer(texture.get("row_pitch", w * pixel), w * pixel)
    path = Path(texture["file"])
    if max(w, h) > 16384 or path.stat().st_size != h * pitch:
        raise ValueError(f"texture extent or byte count mismatch for {path.name}")
    x, y, width, height = texture.get("rect", [0, 0, w, h])
    if (_integer(x) + _integer(width, 1) > w or _integer(y) + _integer(height, 1) > h):
        raise ValueError("texture rectangle outside allocation")
    raw = np.memmap(path, mode="r", dtype=np.uint8)
    values = np.ndarray((h, w, channels), dtype=dtype, buffer=raw, strides=(pitch, pixel, np.dtype(dtype).itemsize))
    values = values[y:y+height, x:x+width]
    if fmt in (19, 20, 21):
        return values[..., :1].astype(np.float32)
    if fmt in (44, 45, 46):
        return (values & 0xffffff).astype(np.float32) / 0xffffff
    if fmt == 24:
        bits = values[..., 0]
        out = np.stack([(bits >> s) & 1023 for s in (0, 10, 20)] + [bits >> 30], axis=-1).astype(np.float32)
        out /= [1023, 1023, 1023, 3]
        return out
    if fmt == 26:
        # Same 5-bit exponent and bias as FP16, no sign, 6/6/5 mantissa bits.
        bits = values[..., 0]
        half = [(((bits >> s) & mask) << shift).astype("<u2").view("<f2")
                for s, mask, shift in ((0, 2047, 4), (11, 2047, 4), (22, 1023, 5))]
        return np.stack(half, axis=-1).astype(np.float32)
    out = values.astype(np.float32)
    if np.issubdtype(values.dtype, np.integer):
        out /= np.iinfo(values.dtype).max
        np.maximum(out, -1, out=out)
    return out[..., [2, 1, 0, 3]] if fmt in (87, 91) else out


def extent(t):
    """Return the full source extent and captured viewport origin in xy order."""
    w, h = t.get("rect", [0, 0, t["width"], t["height"]])[2:]
    full = [t.get("source_width", w), t.get("source_height", h)]
    offset = [t.get("x", 0), t.get("y", 0)]
    if any(type(v) is not int for v in (*full, *offset)) or max(full) > 16384 or min(offset) < 0 or any(
            start + size > limit for start, size, limit in zip(offset, (w, h), full)):
        raise ValueError("invalid source crop")
    return np.array(full, np.float32), np.array(offset, np.float32)


def ue4_project(x, y, z, origin, size, matrix):
    """Row-vector clip transform at captured texel centers, before the raster jitter delta."""
    ndc = ((np.stack([x, y], -1) + origin + .5) / size - .5) * [2, -2]
    previous = ndc @ matrix[:2] + z[..., None] * matrix[2] + matrix[3]
    w = np.where(previous[..., 3] > 0, previous[..., 3], np.nan)
    xy = previous[..., :2] / w[..., None]
    return (xy - ndc) * size * [.5, -.5], previous[..., 2] / w


def ue4_velocity(rg, size):
    """Decode game-written velocity in active render pixels. Red zero is an unwritten texel."""
    return (rg - 32767 / 65535) * size * [-1 / .499, 1 / .499]


def sample_guide(t, color, x, y, jitter=None):
    """Nearest texel from the same normalized source point, with independent ROI origins."""
    guide = read_texture(t)
    color_extent, color_start = extent(color)
    guide_extent, guide_start = extent(t)
    origin = color_start + .5
    if jitter is not None:
        origin += jitter
    scale = guide_extent / color_extent
    # Keep separable grids as broadcastable 1D axes for full-resolution callers.
    ix = np.floor((np.asarray(x, np.float32) + origin[0]) * scale[0] - guide_start[0])
    iy = np.floor((np.asarray(y, np.float32) + origin[1]) * scale[1] - guide_start[1])
    valid_x = (ix >= 0) & (ix < guide.shape[1])
    valid_y = (iy >= 0) & (iy < guide.shape[0])
    valid = valid_x & valid_y
    result = guide[np.where(valid_y, iy, 0).astype(np.int32), np.where(valid_x, ix, 0).astype(np.int32)]
    result[~valid] = np.nan
    return result


def bilinear(previous, x, y):
    """Sample dense or sparse pixel coordinates, returning zero outside the valid mask."""
    h, w = previous.shape[:2]
    valid = (x >= 0) & (x <= w - 1) & (y >= 0) & (y <= h - 1)
    x, y = np.where(valid, x, 0), np.where(valid, y, 0)
    ix, iy = x.astype(np.int32), y.astype(np.int32)
    jx, jy = np.minimum(ix + 1, w - 1), np.minimum(iy + 1, h - 1)
    tx, ty = (x - ix).astype(np.float32), (y - iy).astype(np.float32)
    if previous.ndim == 3:
        tx, ty = tx[..., None], ty[..., None]
    result = ((previous[iy, ix] * (1 - tx) + previous[iy, jx] * tx) * (1 - ty)
              + (previous[jy, ix] * (1 - tx) + previous[jy, jx] * tx) * ty)
    valid &= np.isfinite(result).all(axis=-1) if previous.ndim == 3 else np.isfinite(result)
    result[~valid] = 0
    return result, valid


def warp(previous: np.ndarray, motion: np.ndarray):
    """Current-to-previous xy displacement in pixels, with pixel centers at integer coordinates."""
    if previous.ndim not in (2, 3) or motion.shape != (*previous.shape[:2], 2):
        raise ValueError("motion must be HxWx2 on the color grid")
    h, w = previous.shape[:2]
    return bilinear(previous, np.arange(w, dtype=np.float32) + motion[..., 0],
                    np.arange(h, dtype=np.float32)[:, None] + motion[..., 1])
