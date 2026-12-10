"""Sons of the Forest: the proven 4K single-player Day 00 input sequence."""
from pathlib import Path
import time

import numpy as np
from PIL import Image

SIZE = (3840, 2160)
PREVIEW = (960, 540)
REGIONS = {
    "main": (((95, 474, 192, 505), .88), ((326, 478, 386, 502), .88), ((516, 478, 564, 502), .88)),
    "single": (((118, 389, 167, 417), .88), ((111, 433, 178, 459), .88)),
    "saves": (((420, 47, 539, 82), .88), ((78, 112, 167, 168), .88), ((176, 133, 315, 150), .88)),
    "world": (((300, 115, 600, 350), .53), ((660, 350, 935, 523), .85)),
}
CLICKS = {"main": (.148, .910), "single": (.150, .750), "saves": (.370, .263)}
LOAD_TRACE = (
    "****** Game Activation Sequence ******",
    "LoadSave:Awake()",
    "Sons.Save.SaveGameManager:ReadJsonZip(",
    "Sons.Gameplay.GameSetup.SaveGameActivator:Completed()",
    "Sons.Loading.LoadScene:SetCompleted()",
)
MARKER = "Normal_0_Days_10_11_44.name"


def save_inputs(root):
    targets = sorted(root.glob(f"*/SinglePlayer/*/{MARKER}"))
    if len(targets) != 1:
        raise ValueError("Forest Day 00 needs the unique verified local Day 00 marker")
    marker = targets[0]
    archive, thumbnail = marker.with_name("SaveData.zip"), marker.with_name("SaveDataThumbnail.png")
    if not archive.is_file() or not thumbnail.is_file():
        raise ValueError("Forest Day 00 archive or thumbnail is missing")
    return (marker, archive, thumbnail)


def normalize(image):
    if image.size != SIZE:
        raise ValueError("The verified Forest menu requires a 3840x2160 client")
    return image.convert("L").resize(PREVIEW, Image.Resampling.LANCZOS)


def load_references(root):
    refs = {}
    for stage in REGIONS:
        with Image.open(Path(root) / (stage + ".png")) as raw:
            if raw.size != PREVIEW:
                raise ValueError("Invalid Forest reference size: " + stage)
            ref = raw.convert("L")
        if any(np.asarray(ref.crop(box)).std() <= .1 for box, _minimum in REGIONS[stage]):
            raise ValueError("Missing structure in Forest reference: " + stage)
        refs[stage] = ref
    return refs


def observe_stage(state, image, references):
    if image.size != PREVIEW:
        return False, []
    ref = references[state]
    scores = []
    for box, _ in REGIONS[state]:
        a, b = (np.asarray(frame.crop(box), dtype=np.float32).ravel() for frame in (ref, image))
        scores.append(float(np.corrcoef(a, b)[0, 1]) if a.std() > .1 and b.std() > .1 else -1.)
    matched = all(score >= minimum for score, (_, minimum) in zip(scores, REGIONS[state], strict=True))
    if state == "main" and matched:
        # Both screens retain the same bottom bar; the Single Player submenu is separate.
        matched = not observe_stage("single", image, references)[0]
    return matched, [round(score, 4) for score in scores]


def loaded_since_click(log):
    stage = 0
    for line in log.splitlines():
        if LOAD_TRACE[0] in line:
            stage = 1
        elif stage and LOAD_TRACE[stage] in line:
            stage += 1
            if stage == len(LOAD_TRACE):
                return True
    return False


def navigate(references, observe, click, record, loaded, deadline, *,
             tick=time.monotonic, sleep=time.sleep):
    for stage in REGIONS:
        consecutive = 0
        while tick() < deadline:
            with observe() as image:
                qualified, scores = observe_stage(stage, image, references)
                consecutive = consecutive + 1 if qualified else 0
                if consecutive >= 2 and (stage != "world" or loaded()) and tick() < deadline:
                    record(stage, image, scores)
                    break
            sleep(min(.35, max(0, deadline - tick())))
        else:
            raise TimeoutError("Forest Day 00 did not reach the verified " + stage + " state")
        if stage in CLICKS:
            x, y = CLICKS[stage]
            click(stage, round(x * SIZE[0]), round(y * SIZE[1]))
    return {"scene": "day-00", "save": MARKER}
