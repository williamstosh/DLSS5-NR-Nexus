"""Recognize and enter the proven LAD8 Xbox DX12 manual-02 scene."""
import argparse
import json
from pathlib import Path
import time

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


MANUAL_02 = (
    ("title", "ENTER", 65), ("main", "E", 8), ("slot", "E", 8),
    ("no", "UP", 8), ("yes", "E", 8), ("world", None, 25),
)


def normalize(image, *, preview=False):
    required = SMALL if preview else SIZE
    if image.size != required:
        raise ValueError(f"Expected a {required[0]}x{required[1]} LAD8 client frame")
    rgb = image.convert("RGB")
    return rgb if preview else rgb.resize(SMALL, Image.Resampling.LANCZOS)


def load_references(folder, kind=None):
    stages = tuple(REFS) if kind is None else ("no", "yes") if kind == "no" else (kind,)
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


def navigate_manual_02(references, observe, send, record, deadline, *,
                       before_title_action=None, tick=time.monotonic, sleep=time.sleep):
    """Advance the observed stages once each; never press ahead of the current state."""
    for state, key, budget in MANUAL_02:
        until = min(deadline, tick() + budget)
        while tick() < until:
            with observe(state) as frame:
                if frame.size == SMALL:
                    matched, scores = is_ref(frame, references, state)
                    if matched and tick() < until:
                        record(state, frame, scores)
                        break
            sleep(min(.35, max(0, until - tick())))
        else:
            raise TimeoutError("LAD8 manual 02 did not reach the verified " + state + " state")
        if key:
            if state == "title" and before_title_action:
                before_title_action()
            if tick() >= until:
                raise TimeoutError("LAD8 state confirmation expired before input")
            send(key)
    return {"scene": "manual-02", "slot": 2}


def run_manual_02(window, output, deadline, *, reference_dir=None, event=None, before_title_action=None):
    """Run inside the caller's protected session with an independently proven owned HWND."""
    import desktop
    import runner

    if (window.get("termination_authorized") is not True
            or window.get("title") != "Like a Dragon: Infinite Wealth"
            or Path(window.get("path", "")).name.casefold() != "likeadragon8.exe"):
        raise ValueError("LAD8 manual 02 needs the current test's independently owned game window")
    desktop.require_foreground(window, "LAD8 manual 02")
    directory = Path(output).resolve(strict=True)
    tmp = (runner.ROOT / "tmp").resolve(strict=True)
    if tmp.drive.upper() != "D:" or not directory.is_relative_to(tmp) or not directory.is_dir():
        raise ValueError("LAD8 menu evidence requires the current test directory in D: project tmp")
    template_dir = Path(reference_dir or runner.ROOT / ".local/game-test/lad8-reference").resolve(strict=True)
    if template_dir.drive.upper() != "D:":
        raise ValueError("LAD8 references must be local to D:")
    references = load_references(template_dir)
    scratch = directory / "lad8-latest-client.png"

    def observe(_state):
        desktop.capture(window, scratch, activate=False)
        with Image.open(scratch) as image:
            return normalize(image) if image.size == SIZE else Image.new("RGB", (1, 1))

    def send(key):
        desktop.key(window, key, activate=False)
        if event:
            event("lad8_input", key=key)

    def record(state, frame, scores):
        frame.save(directory / ("lad8-" + state + ".png"))
        if event:
            event("lad8_scene", state=state, scores=scores)

    try:
        scene = navigate_manual_02(references, observe, send, record, deadline,
                                   before_title_action=before_title_action)
        runner.dump(directory / "scene.json", dict(time=runner.stamp(), identity=window, **scene))
        return scene
    finally:
        if scratch.exists():
            scratch.unlink()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--image", type=Path)
    inputs.add_argument("--replay-dir", type=Path, help="Offline stage images named title.png through world.png")
    parser.add_argument("--reference-dir", type=Path, required=True)
    parser.add_argument("--state", choices=tuple(REFS))
    parser.add_argument("--preview", action="store_true", help="Read the historical downsampled 880x495 frame")
    args = parser.parse_args(argv)
    if args.replay_dir:
        if args.state or not args.preview:
            parser.error("--replay-dir requires --preview and does not use --state")
        observed, actions = {}, []
        def observe(state):
            with Image.open(args.replay_dir / (state + ".png")) as image:
                return normalize(image, preview=True)
        def record(state, _frame, scores):
            observed[state] = scores
        try:
            # One archived frame per state; advance virtual time on a mismatch.
            now = [0.]
            def skip_wait(_seconds):
                now[0] += 65.
            receipt = navigate_manual_02(load_references(args.reference_dir), observe, actions.append,
                                        record, 200., tick=lambda: now[0], sleep=skip_wait)
        except TimeoutError as error:
            print(json.dumps({"matched": False, "actions": actions, "states": observed, "error": str(error)}))
            return 1
        except (OSError, ValueError) as error:
            parser.error(str(error))
        print(json.dumps({"matched": True, "actions": actions, "states": observed, **receipt}))
        return 0
    if args.state is None:
        parser.error("--image requires --state")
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
