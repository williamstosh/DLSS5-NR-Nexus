"""Match saved LAD8 Xbox DX12 screenshots against the proven manual-02 scene flow."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image

SIZE = (3840, 2160)
SMALL = (880, 495)
MIN_FOCUS_MARGIN = 0.035
REFS = {
    "title": ("title-prompt.png", ((.436, .851, .559, .887),), (.84,)),
    "main": ("main-menu.png", ((.041, .40, .25, .74),), (.86,)),
    "slot": ("manual-slot-02.png", ((.061, .511, .675, .674), (.222, .514, .462, .648),
                                  (.064, .510, .215, .668)), (.84, .90, .75)),
    "no": ("confirm-read-02.png", ((.20, .281, .80, .454), (.430, .530, .570, .810)), (.89, .80)),
    "yes": ("yes-highlight.png", ((.20, .281, .80, .454), (.430, .530, .570, .810)), (.89, .80)),
    "world": ("stationary-world.png", ((.33, .19, .68, .68), (.69, .07, .95, .72)), (.72, .67)),
}
OPPOSITE = {"no": "yes", "yes": "no"}


def normalize(image, *, preview=False):
    required = SMALL if preview else SIZE
    if image.size != required:
        raise ValueError(f"Expected a {required[0]}x{required[1]} LAD8 client frame")
    rgb = image.convert("RGB")
    return rgb if preview else rgb.resize(SMALL, Image.Resampling.LANCZOS)


def load_references(folder, kind):
    stages = (kind, OPPOSITE[kind]) if kind in OPPOSITE else (kind,)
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


def is_ref(image, references, kind):
    """Return a match and the original per-region correlations."""
    _, regions, minimums = REFS[kind]
    scores = [corr(image, references[kind], region) for region in regions]
    matched = all(score >= minimum for score, minimum in zip(scores, minimums))
    if matched and kind in OPPOSITE:
        other = corr(image, references[OPPOSITE[kind]], regions[-1])
        matched = scores[-1] - other >= MIN_FOCUS_MARGIN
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
