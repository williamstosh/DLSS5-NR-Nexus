"""Previously verified FF XV Steam 05 save loading, using qualified XInput."""
import json
from pathlib import Path
import re
import statistics
import time

from PIL import Image, ImageChops, ImageStat

import desktop


# Match the exact 05 load row, not the animated area of the Load screen.
BIND = (393, 419, 558, 470)
CLOCK = (479, 422, 522, 435)
PLAY_TIME = (466, 455, 503, 468)
NUM = (744, 449, 778, 475)
ROW_ARROW = (358, 399, 379, 417)
OTHER_ARROW = (358, 315, 379, 333)

# Preserve the 05 fixture's original 1350x759 sample size and regions.
CUTS = {
    "opening": ([(325, 254, 1025, 416), (891, 494, 987, 511)], [24, 26]),
    "confirm": ([(590, 324, 763, 348), (631, 416, 718, 432)], [13, 15]),
    "yes-picked": ([(590, 324, 763, 348), (632, 390, 718, 405)], [13, 15]),
    "world": ([(20, 15, 950, 65), (164, 119, 363, 286), (441, 386, 552, 463),
               (798, 660, 1020, 722), (0, 400, 375, 660)], [18, 14, 28, 38, 35]),
    "pause": ([(60, 85, 500, 347)], [18]),
}


def slot_image(frame):
    return frame.convert("RGB").resize((960, 540), Image.Resampling.BOX)


def menu_image(frame):
    return frame.convert("RGB").resize((1350, 759), Image.Resampling.BOX)


def mask_n(frame, box):
    values = frame.crop(box).convert("RGB").tobytes()
    return sum(1 for r, g, b in zip(values[::3], values[1::3], values[2::3])
               if min(r, g, b) >= 200 and max(r, g, b) - min(r, g, b) <= 25)


def text_distance(a, b, box):
    def bright(image):
        return image.crop(box).convert("L").point(lambda p: max(0, p - 153))
    return ImageStat.Stat(ImageChops.difference(bright(a), bright(b))).mean[0]


def bright_iou(a, b, box):
    rx, ry, ex, ey = box

    def mask(frame, region):
        return frame.crop(region).convert("L").point(lambda p: 255 if p >= 159 else 0).convert("1")

    ref = mask(b, box)

    def overlap(dx, dy):
        target = mask(a, (rx + dx, ry + dy, ex + dx, ey + dy))
        either = ImageChops.logical_or(ref, target).histogram()[-1]
        both = ImageChops.logical_and(ref, target).histogram()[-1]
        return both / max(1, either)

    return max(overlap(x, y) for x in (-1, 0, 1) for y in (-1, 0, 1))


def qualify_slot(frame, reference):
    current = slot_image(frame)
    hits = dict(body=text_distance(current, reference, BIND), clock_iou=bright_iou(current, reference, CLOCK),
                time_iou=bright_iou(current, reference, PLAY_TIME), number=text_distance(current, reference, NUM),
                arrow5_white=mask_n(current, ROW_ARROW), arrow4_white=mask_n(current, OTHER_ARROW))
    passed = (hits["body"] < 4.1 and hits["clock_iou"] > .75 and hits["time_iou"] > .86
              and hits["number"] < 4.6 and hits["arrow5_white"] >= 27 and hits["arrow4_white"] < 27)
    return passed, {key: round(value, 2) for key, value in hits.items()}


def distance(a, b, box):
    return statistics.mean(ImageStat.Stat(ImageChops.difference(a.crop(box), b.crop(box))).mean)


def qualify_menu(stage, frame, references):
    sample = menu_image(frame)
    boxes, limits = CUTS[stage]
    reference = references[stage]
    deltas = [round(distance(sample, reference, box), 2) for box in boxes]
    passed = all(delta < limit for delta, limit in zip(deltas, limits, strict=True))
    if stage in ("confirm", "yes-picked"):
        roi = (612, 388, 738, 434)
        alternate = "confirm" if stage == "yes-picked" else "yes-picked"
        passed = passed and distance(sample, references[alternate], roi) - distance(sample, reference, roi) > 3
    return passed, deltas


def load_references(directory):
    path = Path(directory)
    result = {}
    for name in (*CUTS, "slot05"):
        with Image.open(path / (name + ".png")) as frame:
            result[name] = slot_image(frame) if name == "slot05" else menu_image(frame)
    if not qualify_slot(result["slot05"], result["slot05"])[0]:
        raise ValueError("FFXV load row reference does not identify a qualified Slot 05")
    for stage in ("confirm", "yes-picked"):
        if not qualify_menu(stage, result[stage], result)[0]:
            raise ValueError("FFXV confirmation references do not distinguish Yes and No")
    return result


def resolve_05(reference_dir, save_root, sha):
    """Bind the previously qualified slot file and graphics profile without editing either."""
    with (Path(reference_dir) / "target.json").open(encoding="utf-8") as stream:
        pinned = json.load(stream)
    for key in ("save_sha256", "graphics_sha256"):
        if not re.fullmatch(r"[0-9a-fA-F]{64}", pinned.get(key, "")):
            raise ValueError("FFXV reference target is missing a valid " + key)
    matches = [save for save in Path(save_root).glob("*/savestorage/gameplay/slot4/gameplay0.save")
               if sha(save) == pinned["save_sha256"].lower()]
    if len(matches) != 1:
        raise ValueError("Expected one FFXV Steam Slot 05 matching the reviewed save")
    save = matches[0]
    store = save.parents[2]
    graphics = store / "GraphicsConfig.ini"
    if sha(graphics) != pinned["graphics_sha256"].lower():
        raise ValueError("The FFXV graphics configuration differs from the reviewed template")
    return save, graphics


def next_frame(owner, stage, output, references, deadline, timeout, capture_id, event):
    until = min(deadline, time.monotonic() + timeout)
    probe = output / "latest.png"
    while time.monotonic() < until:
        desktop.require_foreground(owner, "FFXV " + stage)
        desktop.capture(owner, probe, activate=False)
        with Image.open(probe) as frame:
            if stage == "slot05":
                ok, evidence = qualify_slot(frame, references[stage])
            else:
                ok, evidence = qualify_menu(stage, frame, references)
        if ok:
            probe.replace(output / ("ffxv-" + stage + "-" + str(capture_id) + ".png"))
            event("ffxv_stage", state=stage, region_evidence=evidence)
            return
        time.sleep(.55)
    raise TimeoutError("FFXV never confirmed " + stage)


def navigate(owner, output, references, controller, deadline, event, verify_module):
    # Every A/UP/START/B is gated by the same actual screen states used by
    # the historical successful route; no time-only menu driving.
    next_frame(owner, "opening", output, references, deadline, 36, 0, event)
    verify_module()
    controller.attach()
    stages = (("opening", 5, "A"), ("slot05", 11, "A"), ("confirm", 8, "UP"),
              ("yes-picked", 8, "A"), ("world", 43, "START"), ("pause", 6, "B"),
              ("world", 7, None))
    for index, (stage, duration, button) in enumerate(stages, 1):
        next_frame(owner, stage, output, references, deadline, duration, index, event)
        if button:
            if time.monotonic() >= deadline:
                raise TimeoutError("FFXV input would consume the reserved exit window")
            controller.press(button)
            time.sleep(.60)
