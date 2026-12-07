"""Match saved LAD8 Xbox DX12 screenshots against the proven manual-02 scene flow."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image

SIZE = (3840, 2160)
SMALL = (880, 495)
REFS = {
    "title": ("title-prompt.png", ((.436, .851, .559, .887),), (.84,)),
    "main": ("main-menu.png", ((.041, .40, .25, .74),), (.86,)),
    "slot": ("manual-slot-02.png", ((.061, .511, .675, .674), (.222, .514, .462, .648),
                                  (.064, .510, .215, .668)), (.84, .90, .75)),
    "no": ("confirm-read-02.png", ((.20, .281, .80, .454),), (.89,)),
    "yes": ("yes-highlight.png", ((.20, .281, .80, .454),), (.89,)),
    "world": ("stationary-world.png", ((.33, .19, .68, .68), (.69, .07, .95, .72)), (.72, .67)),
}


def normalize(image, *, preview=False):
    required = SMALL if preview else SIZE
    if image.size != required:
        raise ValueError(f"Expected a {required[0]}x{required[1]} LAD8 client frame")
    rgb = image.convert("RGB")
    return rgb if preview else rgb.resize(SMALL, Image.Resampling.LANCZOS)


def load_references(folder, kind):
    stages = ("no", "yes") if kind == "no" else (kind,)
    result = {}
    for stage in stages:
        with Image.open(folder / REFS[stage][0]) as image:
            result[stage] = normalize(image, preview=True)
    return result


def roi_box(roi):
    return tuple(round(value * extent) for value, extent in zip(roi, SMALL * 2))


def corr(a, b, roi):
    if a.size != SMALL or b.size != SMALL:
        raise ValueError("Scene matching requires normalized 880x495 images")
    box = roi_box(roi)
    x, y = [np.asarray(image.crop(box).convert("L"), dtype=np.float32).ravel()
            for image in (a, b)]
    return float(np.corrcoef(x, y)[0, 1]) if x.std() > .1 and y.std() > .1 else -1.


def confirm_modal(image, references, kind):
    if image.size != SMALL:
        return False, [-1.] * 4
    # The caller verifies manual 02 immediately before opening this modal.
    backdrop = corr(image, references[kind], REFS[kind][1][0])
    actual = np.asarray(image.convert("L"), dtype=np.float32)
    question = np.asarray(references["yes"].convert("L"), dtype=np.float32)[266:287, 378:500].ravel()
    best = -1.
    # The localized question raster can move slightly during the transition.
    if question.std() > .1:
        for dy in (-2, -1, 0, 1, 2):
            for dx in (-2, -1, 0, 1, 2):
                sample = actual[266 + dy:287 + dy, 378 + dx:500 + dx].ravel()
                if sample.std() > .1:
                    best = max(best, float(np.corrcoef(question, sample)[0, 1]))
    pixels = np.asarray(image.convert("RGB"), dtype=np.int16)

    def gold(y):
        r, g, b = np.moveaxis(pixels[y - 5:y + 6, 376:506, :3], -1, 0)
        return float(((r > 95) & (g > 80) & (r - b > 42) & (g - b > 35)).mean())

    yes, no = gold(322), gold(351)
    expected, other = (no, yes) if kind == "no" else (yes, no)
    matched = backdrop >= .89 and best >= .90 and expected >= .70 and other <= .12
    return matched, [round(score, 4) for score in (backdrop, best, yes, no)]


def is_ref(image, references, kind):
    """Match one requested scene using the evidence specific to that stage."""
    if kind in ("no", "yes"):
        return confirm_modal(image, references, kind)
    _, regions, minimums = REFS[kind]
    scores = [corr(image, references[kind], region) for region in regions]
    matched = all(score >= minimum for score, minimum in zip(scores, minimums))
    return matched, [round(score, 4) for score in scores]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, required=True)
    parser.add_argument("--reference-dir", type=Path, required=True)
    parser.add_argument("--state", choices=tuple(REFS), required=True)
    parser.add_argument("--preview", action="store_true", help="Read the historical downsampled 880x495 frame")
    args = parser.parse_args(argv)
    try:
        refs = load_references(args.reference_dir, args.state)
        with Image.open(args.image) as image:
            scene = normalize(image, preview=args.preview)
        matched, scores = is_ref(scene, refs, args.state)
    except (OSError, ValueError) as err:
        parser.error(str(err))
    print(json.dumps({"state": args.state, "matched": matched, "scores": scores}))
    return 0 if matched else 1


if __name__ == "__main__":
    raise SystemExit(main())
