"""State-gated Stray navigation ported from the successful Dead City runs."""
import math
from pathlib import Path
import struct
import time

from PIL import Image

# At a normalized 1280×720, the masks isolate the focused menu controls and
# the stable landmarks in the Slot 1 save. Use references from the same scene,
# language, menu layout and display mode as the run.
REGIONS = {
    "start-game": (((595, 548, 687, 645), .98),),
    "slot": (((565, 109, 712, 143), .75), ((111, 418, 439, 434), .80)),
    "continue": (((231, 481, 322, 581), .78), ((565, 109, 712, 143), .75)),
    "gameplay": (((284, 194, 976, 588), .73),),
}


DEAD_CITY = "/Game/Map/_MainGame/02_DeadCity/DeadCity_ZONE"


def saved_zone(path):
    """The GVAS ZoneName identifies the reviewed save; pixels confirm gameplay."""
    data = Path(path).read_bytes()
    marker = b"\x09\x00\x00\x00ZoneName\x00\x0d\x00\x00\x00NameProperty\x00"
    offset = data.find(marker) + len(marker)
    if data[:4] != b"GVAS" or offset < len(marker) or offset + 13 > len(data):
        raise ValueError("Stray save lacks the supported GVAS ZoneName property")
    size, index, guid, length = struct.unpack_from("<IIBi", data, offset)
    value = data[offset + 13:offset + 13 + length]
    if index or guid or not 2 <= length <= 1024 or size != 4 + length or len(value) != length or value[-1] != 0:
        raise ValueError("Stray save ZoneName property is malformed")
    return value[:-1].decode("utf-8")


def image(path):
    with Image.open(path) as original:
        return original.convert("L").resize((1280, 720), Image.Resampling.LANCZOS)


def vector(frame, roi):
    data = frame.crop(roi).resize((64, 24), Image.Resampling.BILINEAR).tobytes()
    mean = sum(data) / len(data)
    centered = [value - mean for value in data]
    norm = math.sqrt(sum(value * value for value in centered))
    return [value / norm for value in centered] if norm > 1e-6 else centered


def scores(stage, frame, reference):
    return [sum(left * right for left, right in zip(vector(frame, roi), expected))
            for (roi, _), expected in zip(REGIONS[stage], reference, strict=True)]


def load_references(directory):
    states = {}
    for stage, regions in REGIONS.items():
        with image(Path(directory) / (stage + ".png")) as reference:
            states[stage] = [vector(reference, roi) for roi, _ in regions]
        if not all(any(channel) for channel in states[stage]):
            raise ValueError("Missing structure in Stray reference: " + stage)
    return states


def matches(stage, frame, references, minimum=0):
    result = scores(stage, frame, references[stage])
    return all(score >= max(minimum, threshold)
               for score, (_, threshold) in zip(result, REGIONS[stage], strict=True)), result


def navigate(references, observe, confirm, record, seconds, *, tick=time.monotonic, sleep=time.sleep):
    """Run the real entry's menu sequence; advance only on consecutive frame matches."""
    deadline = tick() + seconds
    previous, pressed_at = None, 0
    for stage in REGIONS:
        stable, retried_previous = 0, False
        while tick() < deadline:
            with observe() as frame:
                qualifies, result = matches(stage, frame, references)
                if stage == "slot" and scores("continue", frame, references["continue"])[0] >= .78:
                    qualifies = False
                stable = stable + 1 if qualifies else 0
                if stable >= 2:
                    record(stage, frame, result)
                    break
                if (not qualifies and previous and not retried_previous and tick() - pressed_at >= 3
                        and matches(previous, frame, references, minimum=.95)[0]):
                    # A confirmed unchanged prior screen may have missed its one
                    # key press. Never retry against an unknown/transitional screen.
                    confirm()
                    retried_previous = True
            sleep(.35)
        else:
            raise TimeoutError("Stray scene never confirmed: " + stage)
        if stage != "gameplay":
            confirm()
            pressed_at = tick()
        previous = stage
