"""Check a UE4 SM5 temporal resolve hypothesis against captured D3D11 dispatches.

Only consumes manifests returned by scene_feed.load_frames. Matching bindings and
resource continuity do not prove that the GPU read those pixels or that replacing
the dispatch preserves history, later consumers and pipeline state.
"""

from __future__ import annotations

from collections import Counter
import math
from pathlib import Path
import re
from struct import unpack_from


FIVE_TAP_PROFILE = "ue4-sm5-native-gaussian5/1"


class _Incompatible(Exception):
    """Profile failure with a diagnostic identifier safe for the report."""


def _constants(frame, slot, required):
    # A D3D11.1 binding can start partway into a buffer. The capture contains
    # exactly that bound range, so shader offsets are relative to byte zero.
    rows = [cb for cb in frame.get("constant_buffers", []) if cb.get("slot") == slot]
    if len(rows) != 1:
        return None
    cb = rows[0]
    size, offset = cb.get("size"), cb.get("offset")
    if (type(size) is not int or type(offset) is not int or size % 16 or offset % 16
            or offset < 0 or not required <= size <= 65536):
        return None
    path = Path(cb["file"])
    with path.open("rb") as source:
        data = source.read(size + 1)
    return data if len(data) == size else None


def _extent(data, register):
    width, height, inv_w, inv_h = unpack_from("<4f", data, 16 * register)
    if not all(v.is_integer() and 1 <= v <= 16384 and math.isclose(v * inv, 1.0, rel_tol=1e-6)
               for v, inv in ((width, inv_w), (height, inv_h))):
        return None
    return [int(width), int(height)]


def _texture_size(view):
    size = [view.get("width"), view.get("height")]
    if not all(type(v) is int and 1 <= v <= 16384 for v in size):
        raise _Incompatible("invalid_texture_extent")
    return size


def _filter_phase(globals_cb, view_cb, slots, render, output):
    """Check the native-grid permutation in which b0.c28 contains an extent, not pixel jitter."""
    if ([slot["format"] for slot in slots] != [2, 10, 21, 11, 22, 10]
            or _texture_size(output) != render or _texture_size(slots[1]) != render
            or any(_extent(globals_cb, i) != render for i in (19, 21, 23, 28))
            or _extent(view_cb, 132) != render
            or unpack_from("<4I", globals_cb, 20 * 16) != (0, 0, render[0] - 1, render[1] - 1)):
        raise _Incompatible("different_native_filter_layout")

    # Opposite taps of exp(-k * distance^2) give k from their product relative to
    # the center and the subpixel phase from their ratio. Reject a different kernel
    # even if it would produce precisely the offset declared by the view.
    weights = [unpack_from("<f", globals_cb, i * 16)[0] for i in range(10, 15)]
    if not all(0 < w < 1 for w in weights) or abs(sum(weights) - 1) > 1e-5:
        raise _Incompatible("invalid_filter_weights")
    up, left, center, right, down = weights
    phase = []
    for negative, positive in ((left, right), (up, down)):
        coefficient = -.5 * math.log(negative * positive / (center * center))
        if abs(coefficient - 2.29) > 1e-5:
            raise _Incompatible("different_filter_kernel")
        phase.append(math.log(positive / negative) / (4 * coefficient))
    return phase


def assess_temporal_passes(manifests: list[dict]) -> list[dict]:
    """Report independent read-only evidence. No outcome authorizes suppressing a pass."""
    rows = []
    seen = Counter()
    records = {}
    valid = []
    for index, frame in enumerate(manifests):
        if frame.get("api") != "d3d11" or frame.get("schema") != "scene-feed/1":
            continue
        shader = str(frame.get("shader", "")).lower()
        if not re.fullmatch(r"0x[0-9a-f]{8}", shader):
            shader = None
        stage = frame.get("stage")
        row = {"manifest_index": index, "frame": frame["frame"], "shader": shader,
               "profile": "ue4-sm5-temporal-cs", "suppress_original": False,
               "status": "unverified", "reasons": []}
        if type(frame.get("pass")) is int:
            row["pass"] = frame["pass"]
        rows.append(row)
        if stage != "cs":
            row["reasons"].append("outside_compute_profile")
            continue
        scope = (frame["session"], frame["stream"], frame["view"], shader)
        key = (*scope, frame["frame"])
        seen[key] += 1
        row["view_identified"] = frame["view"] != "unknown"
        if not shader or "unknown" in scope[:2]:
            row["reasons"].append("missing_scope")
        if frame.get("bindings_complete") is not True:
            row["reasons"].append("unconfirmed_bindings")

        # Test one observed layout. Reflection/denoising can bind the same kinds
        # of textures. A guide label or screen-sized target alone is insufficient.
        try:
            inputs, outputs = frame.get("inputs", []), frame.get("outputs", [])
            if not inputs or not outputs:
                row["reasons"].append("missing_views")
                continue
            if any(not isinstance(v, dict) for v in (*inputs, *outputs)):
                raise _Incompatible("invalid_view")
            if len(outputs) != 1 or outputs[0].get("binding") != "cs.uav.0":
                raise _Incompatible("auxiliary_or_unexpected_output")
            output = outputs[0]
            views = {v.get("binding"): v for v in inputs}
            if len(views) != len(inputs):
                raise _Incompatible("ambiguous_input")
            if set(views) != {f"cs.srv.{i}" for i in range(6)}:
                row["reasons"].append("other_or_partial_input_layout")
                continue
            slots = [views[f"cs.srv.{i}"] for i in range(6)]
            exposure, color, depth, motion, stencil, history = slots
            if (exposure.get("format") != 2 or _texture_size(exposure) != [1, 1]
                    or color.get("format") not in (26, 10) or depth.get("format") != 21
                    or motion.get("format") not in (11, 35) or stencil.get("format") != 22
                    or history.get("format") != 10 or output.get("format") != 10):
                raise _Incompatible("different_view_layout")
            if any(v.get("mip") != 0 for v in (*slots, output)):
                raise _Incompatible("non_base_or_unknown_mip")
            ids = [v.get("id") for v in (*slots, output)]
            if any(type(identity) is not int or not 0 < identity < 2**64 for identity in ids):
                row["reasons"].append("unstable_resource_identity")
                continue
            # Only the depth and stencil aspects may share their allocation.
            if depth["id"] != stencil["id"] or len(set(ids)) != 6:
                raise _Incompatible("resource_alias_or_split_depth_stencil")
            if _texture_size(motion) == [1, 1]:
                raise _Incompatible("placeholder_motion")
            if any(_texture_size(v) != _texture_size(color) for v in (depth, motion, stencil)):
                raise _Incompatible("different_guide_grid")
            if _texture_size(history) != _texture_size(output):
                raise _Incompatible("different_history_grid")

            globals_cb = _constants(frame, 0, 29 * 16)
            view_cb = _constants(frame, 1, 136 * 16)
            if globals_cb is None or view_cb is None:
                row["reasons"].append("missing_or_incomplete_constants")
                continue
            # Cross-check the dispatch's own output bounds, the pooled input
            # allocation and the camera's active extent. These can all differ.
            allocation = _extent(globals_cb, 19)
            target = _extent(globals_cb, 23)
            render = _extent(view_cb, 130)
            if not allocation or not target or not render:
                raise _Incompatible("unconfirmed_extent_constants")
            if (allocation != _texture_size(color) or any(t > a for t, a in zip(target, _texture_size(output)))
                    or any(v > min(a, t) for v, a, t in zip(render, allocation, target))
                    or unpack_from("<2f", view_cb, 129 * 16) != (0, 0)
                    or unpack_from("<4f", globals_cb, 24 * 16) != (0, 0, *target)):
                raise _Incompatible("inconsistent_or_offset_rectangles")
            if frame.get("groups") != [(target[0] + 7) // 8, (target[1] + 7) // 8, 1]:
                raise _Incompatible("dispatch_extent_mismatch")
            if frame.get("threads") != [8, 8, 1]:
                row["reasons"].append("unconfirmed_thread_group")
            row.update(rendered_size=render, output_size=target, color_allocation=allocation,
                       output_allocation=_texture_size(output),
                       lower_resolution=all(r < t for r, t in zip(render, target)))

            projection = unpack_from("<2f", view_cb, 30 * 16)
            jitter = unpack_from("<4f", view_cb, 126 * 16)
            jitter_px = [jitter[0] * render[0] / 2, -jitter[1] * render[1] / 2]
            previous_px = [jitter[2] * render[0] / 2, -jitter[3] * render[1] / 2]
            if _extent(globals_cb, 28):
                pixel_phase = _filter_phase(globals_cb, view_cb, slots, render, output)
                row.update(profile=FIVE_TAP_PROFILE, filter_phase_px=pixel_phase)
            else:
                pixel_phase = unpack_from("<2f", globals_cb, 28 * 16)
            if (jitter[:2] != projection or not all(abs(v) <= 1 for v in (*jitter_px, *previous_px))
                    or not all(abs(v - p) < 1e-5 for v, p in zip(jitter_px, pixel_phase))):
                raise _Incompatible("inconsistent_projection_jitter")
            clip = unpack_from("<16f", view_cb, 122 * 16)
            if not all(map(math.isfinite, clip)) or any(abs(clip[i]) < 1e-6 for i in (0, 5, 15)):
                raise _Incompatible("invalid_clip_to_previous")
            history_multiplier, _, reject_history = unpack_from("<ffI", globals_cb)
            pre_exposure, eye_multiplier = unpack_from("<2f", view_cb, 135 * 16 + 4)
            if (not all(math.isfinite(v) and v > 0 for v in (eye_multiplier, pre_exposure, history_multiplier))
                    or not math.isclose(pre_exposure * eye_multiplier, 1, rel_tol=1e-5)):
                raise _Incompatible("invalid_exposure_or_history_multiplier")
            row.update(jitter_px_candidate=jitter_px, previous_jitter_px_candidate=previous_px,
                       pre_exposure_candidate=pre_exposure, eye_multiplier_candidate=eye_multiplier,
                       history_multiplier_candidate=history_multiplier)
            if frame["reset"] or reject_history:
                row["reasons"].append("history_reset")
                continue
            records[key] = (row, output["id"])
            valid.append((key, row, history["id"]))
        except _Incompatible as error:
            row.update(status="incompatible")
            row["reasons"].append(str(error))
        except (OSError, KeyError, TypeError, AttributeError, ValueError):
            row["reasons"].append("invalid_capture_metadata")

    # Check adjacent frames within a single stream and view. Recycled resources
    # across a capture gap or duplicated dispatches cannot establish history.
    for key, row, history in valid:
        previous = (*key[:-1], key[-1] - 1)
        if seen[key] != 1 or seen[previous] > 1:
            row["reasons"].append("ambiguous_dispatch")
        elif previous not in records:
            row["reasons"].append("missing_adjacent_dispatch")
        else:
            prior, prior_output = records[previous]
            if prior_output != history:
                row["reasons"].append("previous_output_not_bound_as_history")
            elif prior["profile"] != row["profile"]:
                row["reasons"].append("temporal_profile_change")
            elif prior["rendered_size"] != row["rendered_size"] or prior["output_size"] != row["output_size"]:
                row["reasons"].append("resolution_transition")
            elif prior["jitter_px_candidate"] != row["previous_jitter_px_candidate"]:
                row["reasons"].append("previous_jitter_mismatch")
            elif not math.isclose(prior["pre_exposure_candidate"] * row["history_multiplier_candidate"],
                                  row["pre_exposure_candidate"], rel_tol=1e-5):
                row["reasons"].append("history_exposure_mismatch")
            elif prior["jitter_px_candidate"] == row["jitter_px_candidate"]:
                row["reasons"].append("no_jitter_change")
            elif "unconfirmed_bindings" in prior["reasons"] or "unconfirmed_thread_group" in prior["reasons"]:
                row["reasons"].append("unconfirmed_prior_bindings")
            else:
                row["history_from_frame"] = prior["frame"]
                if not row["reasons"]:
                    row["status"] = "read_only_match"
    return rows
