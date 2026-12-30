"""Opt-in, local Layer View of a saved Scene Feed frame, including unclassified planes.

Depth, motion and reprojection colours adapted from MFG Unlocker v1.8.2,
source/native/scene_feed/shaders/view.hlsl (MIT, see third_party/mfg-unlocker/LICENSE).
The previews describe saved pixels, not live consumption by an SDK.
"""

import numpy as np
from PIL import Image, ImageDraw

from scene_feed import bilinear, read_texture


def _ramp(values, stops, colors):
    return np.stack([np.interp(values, stops, component) for component in zip(*colors)], axis=-1)


def _depth(stored, reversed_z):
    if reversed_z is None:
        return np.repeat(stored[..., None], 3, axis=-1)
    near = stored if reversed_z else 1 - stored
    t = (1 + .25 * np.log10(np.maximum(near, 1e-8))) * 6
    rgb = _ramp(t, range(7), ((.35, .10, .55), (.15, .30, .95), (.10, .75, .90),
                               (.20, .80, .25), (.95, .90, .15), (1., .55, .05), (.95, .12, .08)))
    rgb[near <= 0] = 0
    rgb[~np.isfinite(stored)] = (1, 0, 1)
    return rgb


def _image(rgb):
    clipped = np.clip(rgb, 0, 1)
    clipped[~np.isfinite(rgb).all(axis=-1)] = (1, 0, 1)
    return Image.fromarray(np.rint(clipped * 255).astype(np.uint8))


def _motion(delta, shape):
    angle = np.arctan2(delta[..., 1], -delta[..., 0]) / (2 * np.pi)
    hue = np.clip(np.abs((angle[..., None] + (1., 2 / 3, 1 / 3)) % 1 * 6 - 3) - 1, 0, 1)
    image = _image(hue * (1 - np.exp(-np.hypot(*np.moveaxis(delta, -1, 0)) / 8))[..., None])
    draw = ImageDraw.Draw(image)
    cell = max(16, image.height // 36)
    scale = np.asarray(image.size) / shape[::-1]
    for y in range(cell // 2, image.height, cell):
        for x in range(cell // 2, image.width, cell):
            tail = delta[y, x] * scale
            if np.isfinite(tail).all():
                tail /= max(1., np.linalg.norm(tail) / (1.5 * cell))
                draw.line((x, y, x + tail[0], y + tail[1]), fill="white")
                draw.ellipse((x - 1, y - 1, x + 1, y + 1), fill="white")
    return image


def _check(previous, current, x, y, delta):
    height, width = current.shape
    px, py = x + delta[..., 0], y + delta[..., 1]
    visible = (px >= 0) & (py >= 0) & (px <= width - 1) & (py <= height - 1)
    still = np.zeros_like(px)
    moved = np.zeros_like(px)
    for dy in (-2, 0, 2):
        for dx in (-2, 0, 2):
            ix, iy = np.clip(x + dx, 0, width - 1), np.clip(y + dy, 0, height - 1)
            warped, _ = bilinear(previous, np.clip(px + dx, 0, width - 1), np.clip(py + dy, 0, height - 1))
            still += np.abs(current[iy, ix] - previous[iy, ix]) / 9
            moved += np.abs(current[iy, ix] - warped) / 9
    ratio = moved / np.maximum(still, .0001)
    verdict = _ramp(ratio, (.5, 1., 1.25), ((.10, .90, .20), (1., .85, .10), (1., .15, .10)))
    weight = (visible * np.clip((np.maximum(still, moved) - .01) * 12, 0, 1))[..., None]
    return _image((1 - weight) * current[y, x, None] * .35 + weight * verdict)


class Layers:
    def __init__(self, out, frame):
        self.out = out
        self.frame = frame
        self.rows = []
        self.constants = []

    def _save(self, image, mode, info):
        name = f"layer-{self.frame}-{len(self.rows):04d}.png"
        image.save(self.out / name)
        self.rows.append(dict(info, mode=mode, file=name, status="saved"))

    def _raw(self, pixels, info, reverse=None):
        # Keep the source dump intact. Bound only the offline thumbnail, not capture eligibility.
        step = max(1, (max(pixels.shape[:2]) + 767) // 768)
        pixels = pixels[::step, ::step]
        if pixels.ndim == 2:
            pixels = pixels[..., None]
        if info["kind"] == "depth":
            info["reversed"] = reverse
            self._save(_image(_depth(pixels[..., 0], reverse)), "depth", info)
        elif pixels.shape[-1] == 2:
            # The encoding of a generic RG plane is unknown. Show each channel's min..max.
            finite = np.where(np.isfinite(pixels), pixels, np.nan)
            rgb = np.zeros((*pixels.shape[:2], 3), np.float32)
            limits = []
            for i in range(2):
                channel = finite[..., i]
                values = channel[np.isfinite(channel)]
                lo, hi = (float(values.min()), float(values.max())) if values.size else (0., 0.)
                limits.append([lo, hi])
                rgb[..., i] = (channel - lo) / (hi - lo) if hi > lo else channel
            self._save(_image(rgb), "raw_rg", dict(info, channel_limits=limits))
        elif pixels.shape[-1] == 1:
            channel = pixels[..., 0]
            if channel.dtype == np.uint8:
                channel = channel / 255.
            self._save(_image(np.repeat(channel[..., None], 3, axis=-1)), "scalar", info)
        else:
            self._save(_image(pixels[..., :3]), "rgb_clipped", info)

    def _bindings(self, dash, timeline):
        # A range overlaps recorded matrix bytes. That does not prove which shader read them.
        offsets = {}
        for matrix in timeline.get("matrices") or []:
            buffer = dash.int_field(matrix, "buffer", 0)
            offset = dash.int_field(matrix, "offset", 0)
            if buffer is not None and offset is not None:
                offsets.setdefault(buffer, set()).add(offset)
        for event in timeline.get("passes") or []:
            if not isinstance(event, dict):
                continue
            for source in ("first_work_cbv", "root_cbv_updates"):
                for cb in event.get(source) or []:
                    buffer = dash.int_field(cb, "buffer", 0)
                    base = dash.int_field(cb, "offset", 0)
                    size = dash.int_field(cb, "bytes", 0)
                    if buffer is None or base is None or size is None:
                        continue
                    record = dict(source=source, pass_index=dash.int_field(event, "i", 0), buffer=buffer,
                                  offset=base, bytes=size, matrix_offsets=sorted(
                                      off for off in offsets.get(buffer, ()) if base <= off and off + 64 <= base + size))
                    if source == "first_work_cbv":
                        record.update(stage=cb.get("stage"), slot=dash.int_field(cb, "slot", 0))
                    else:
                        fields = ("before_work", "stages", "parameter", "heap", "cpu_page", "scanned")
                        record.update({key: dash.int_field(cb, key, 0) for key in fields})
                    self.constants.append(record)

    def census(self, dash, folder, census, audit):
        seen = set()
        for ref in audit.refs:
            if ref.frame != self.frame:
                continue
            seen.add(ref.resource)
            info = dict(resource=ref.resource, kind=ref.kind, when=ref.when, burst=ref.burst, index=ref.index,
                        format=ref.src_format, source=[ref.src_w, ref.src_h], decimation=ref.decimation)
            pixels = dash.read_dump_pixels(folder, ref) if ref.status == "ok" else None
            if pixels is None:
                self.rows.append(dict(info, status=ref.status, reason=ref.reason))
            else:
                self._raw(pixels, info)
        for burst in census.bursts.values():
            for record in burst.values():
                if record.get("frame") != self.frame:
                    continue
                for dump in record.get("dumps", []):
                    if isinstance(dump, dict) and "skipped" in dump:
                        rid = dash.int_field(dump, "resource", 0)
                        seen.add(rid)
                        self.rows.append(dict(resource=rid, status="skipped", reason=str(dump["skipped"])))
        for timeline in census.timelines:
            if timeline.get("frame") != self.frame:
                continue
            self._bindings(dash, timeline)
            for resource in timeline.get("resources") or []:
                rid = dash.int_field(resource, "id", 0)
                if rid is not None and rid not in seen:
                    self.rows.append(dict(resource=rid, status="metadata_only"))
                    seen.add(rid)

    def capture(self, frames):
        for index, frame in enumerate(frames):
            if frame["frame"] != self.frame:
                continue
            for cb in frame.get("constant_buffers", []):
                self.constants.append(dict(source="captured_range", manifest_index=index, slot=cb.get("slot"),
                                           offset=cb.get("offset"), bytes=cb.get("size")))
            textures = ([frame["color"]] if frame["color"] else []) + frame["candidates"]
            for texture in textures:
                info = dict(manifest_index=index, binding=texture.get("binding"), resource=texture.get("id"),
                            kind=texture["kind"], format=texture["format"])
                try:
                    pixels = read_texture(texture)
                except (OSError, ValueError) as exc:
                    self.rows.append(dict(info, status="unreadable", reason=type(exc).__name__))
                    continue
                self._raw(pixels, info, texture.get("reversed"))
            for item in [*frame.get("inputs", []), *frame.get("outputs", [])]:
                if not any((item.get("id"), item.get("binding")) == (t.get("id"), t.get("binding")) for t in textures):
                    self.rows.append(dict(manifest_index=index, binding=item.get("binding"), resource=item.get("id"),
                                          status="metadata_only"))

    def motion(self, previous, current, x, y, delta, info):
        self._save(_motion(delta, current.shape), "motion", info)
        self._save(_check(previous, current, x, y, delta), "reprojection_check", info)

    def report(self):
        return dict(frame=self.frame, scope="offline_observations_only", planes=self.rows, constants=self.constants,
                    saved=sum(row["status"] == "saved" for row in self.rows))
