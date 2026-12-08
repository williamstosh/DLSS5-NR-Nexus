"""PAL7 scene checks reused from observed DX12 title and save flows."""
import argparse
import json
import math
import re
from pathlib import Path, PureWindowsPath

import numpy as np
from PIL import Image

SIZE = (3840, 2160)
CONTINUE_X = 1955
MENU_ROWS = ((1251, 185), (1348, 250), (1650, 250))
MENU_MIN_SCORE = 0.90
SAVE_NAME = "110.sav"
CONTINUE_SAVE = "103.sav"
CONTINUE_IMAGE = "continue-4k.png"
LOGIN_DONE = re.compile(
    r"^\[(\d{4}\.\d{2}\.\d{2}-\d{2}\.\d{2}\.\d{2}:\d{3})\]\[\s*\d+\]"
    r"LogLoad: Took [\d.]+ seconds to LoadMap\(/Game/Designer/Level/Login\)$")
WORLD_ACTORS = "LogStreaming: Display: UWorld::AddToWorld: routing Initialize on actors for /Game/Designer/Level/Level_001/"
WORLD_RENDER = "LogD3D12RHI: Creating RTPSO "
LOAD_PREFIX = "LoadGame, Load from "
MAP_LOADED = "Loading Done  map resoure: 1001"


def glyph(image, x, y, width):
    roi = image.crop((x - width // 2, y - 31, x + width // 2, y + 31))
    return np.asarray(roi.convert("RGB")).min(axis=2) > 223


def shape_score(template, observed):
    overlap = np.count_nonzero(template & observed)
    full = math.sqrt(np.count_nonzero(template) * np.count_nonzero(observed))
    return float(overlap) / max(1, full)


def locate_continue(scene, reference):
    """Return the 4K client point and three shape scores, or None."""
    if scene.size != SIZE or reference.size != SIZE:
        return None
    templates = [glyph(reference, CONTINUE_X, y, width) for y, width in MENU_ROWS]
    possibilities = []
    for dx in (-4, 0, 4):
        for dy in (-5, 0, 5):
            scores = [shape_score(template, glyph(scene, CONTINUE_X + dx, y + dy, width))
                      for template, (y, width) in zip(templates, MENU_ROWS)]
            if min(scores) >= MENU_MIN_SCORE:
                possibilities.append((min(scores), dx, dy, scores))
    if not possibilities:
        return None
    # All passing offsets are inside the same observed control.
    _, dx, dy, scores = max(possibilities)
    return CONTINUE_X + dx, MENU_ROWS[0][0] + dy, scores


def reference_image(path):
    with Image.open(path) as image:
        reference = image.convert("RGB")
    if locate_continue(reference, reference) is None:
        raise ValueError("PAL7 reference must contain three visible glyphs in the verified 4K layout")
    return reference


def latest_continue_save(save_root):
    matches = sorted(save_root.glob(f"*/{CONTINUE_SAVE}"))
    if len(matches) != 1:
        raise ValueError("PAL7 Continue needs a unique local 103.sav")
    expected = matches[0]
    peers = [p for p in expected.parent.glob("*.sav") if p.stem.isdecimal()]
    latest_ns = max(p.stat().st_mtime_ns for p in peers)
    newest = [p for p in peers if p.stat().st_mtime_ns == latest_ns]
    if newest != [expected]:
        raise ValueError("PAL7 Continue would not select the verified 103.sav")
    return expected


def login_ready(log, game_started):
    earliest = game_started.strftime("%Y.%m.%d-%H.%M.%S:%f")[:-3]
    return any(match and match[1] >= earliest
               for match in map(LOGIN_DONE.fullmatch, log.splitlines()))


def loaded_save_103(session_log):
    """Match a fresh ordered save request, then real Level_001 activity or map completion."""
    requested = False
    actors = False
    complete = False
    for line in session_log.splitlines():
        if LOAD_PREFIX in line:
            name = PureWindowsPath(line.split(LOAD_PREFIX, 1)[1].strip()).name.casefold()
            if name in ("global.sav", "meta_data.sav"):
                continue
            if name != CONTINUE_SAVE:
                raise ValueError("PAL7 Continue opened a different save")
            requested, actors, complete = True, False, False
        elif requested:
            if line.rstrip().removesuffix(".").rstrip().endswith(MAP_LOADED):
                complete = True
            elif WORLD_ACTORS in line:
                actors = True
            elif actors and WORLD_RENDER in line:
                complete = True
    return complete


def loaded_save_110(session_log):
    """Check an already isolated session log suffix, not a full historical log."""
    requested = False
    complete = False
    for line in session_log.splitlines():
        if LOAD_PREFIX in line:
            save_path = line.split(LOAD_PREFIX, 1)[1].strip()
            if PureWindowsPath(save_path).name.casefold() != SAVE_NAME:
                raise ValueError("Different PAL7 save requested; discard this evidence window")
            requested = True
            complete = False
        elif requested and line.rstrip().removesuffix(".").rstrip().endswith(MAP_LOADED):
            complete = True
    return complete


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    samples = parser.add_mutually_exclusive_group(required=True)
    samples.add_argument("--image", type=Path, help="Captured 3840x2160 client image")
    samples.add_argument("--log", type=Path, help="Isolated PAL7 session log or file with a known --offset")
    parser.add_argument("--reference", type=Path, help="Matching 3840x2160 title frame from the known layout")
    parser.add_argument("--offset", type=int, help="Starting byte offset of the current session in --log")
    args = parser.parse_args(argv)
    if args.image:
        if args.reference is None or args.offset is not None:
            parser.error("--image needs --reference and does not accept --offset")
        try:
            with Image.open(args.image) as seen, Image.open(args.reference) as ref:
                hit = locate_continue(seen, ref)
        except (OSError, ValueError) as err:
            parser.error(str(err))
        result = {"scene": "continue-menu", "matched": hit is not None}
        if hit is not None:
            x, y, scores = hit
            result.update(client_point=[x, y], shape_scores=scores)
    else:
        if args.reference is not None or (args.offset is not None and args.offset < 0):
            parser.error("--log accepts a non-negative --offset, not --reference")
        try:
            with args.log.open("rb") as stream:
                stream.seek(args.offset or 0)
                confirmed = loaded_save_110(stream.read().decode("utf-8", "replace"))
        except (OSError, ValueError) as err:
            parser.error(str(err))
        result = {"scene": "save-110-map-1001", "matched": confirmed}
    print(json.dumps(result, ensure_ascii=False))
    return 0 if result["matched"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
