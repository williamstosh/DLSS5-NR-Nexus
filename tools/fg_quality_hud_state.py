"""Deterministic menu state, continuous fade and moving-world controls for FG."""
import argparse
import csv
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

from fg_quality_hud import digest
from fg_quality_manifest import validate_manifest, select_uniform_groups

ROOT = Path(__file__).resolve().parents[1]
W, H, N = 1024, 512, 13
CASES = ('flat-state-dark', 'flat-state-light', 'flat-motion', 'flat-fade')


def glyph_line(cols, x, y):
    img = Image.new('L', (W, H))
    d = ImageDraw.Draw(img)
    for i in range(cols):
        x0 = x + 18*i
        d.rectangle((x0, y, x0+3, y+22), fill=255)
        d.rectangle((x0+1, y, x0+12, y+3), fill=255)
        d.rectangle((x0+1, y+19, x0+12, y+22), fill=255)
        d.rectangle((x0+7, y+4, x0+10, y+18) if i%2 else (x0+1, y+9, x0+12, y+12), fill=255)
    return np.asarray(img) > 0


def render(case, i, glyphs):
    a = np.zeros((H, W, 4), dtype=np.uint8)
    a[..., 3] = 255
    a[..., :3] = 164 if case == 'flat-state-light' else 25
    if case.startswith('flat-state'):
        selected = int(i >= 5)
        y = 132 + 55*selected
        bar = (65, 51, 25) if case == 'flat-state-dark' else (58, 97, 157)
        a[y:y+43, 125:450, :3] = bar
        for j, mask in enumerate(glyphs):
            value = 220 if j == selected else (105 if case == 'flat-state-dark' else 40)
            a[mask, :3] = value
    elif case == 'flat-fade':
        t = i/(N-1)
        for j, mask in enumerate(glyphs):
            a[mask, :3] = round(220-140*t if j == 0 else 80+140*t)
    elif case == 'flat-motion':
        x, y = 350+6*i, 200
        a[y:y+40, x:x+40, :3] = (192, 180, 164)
        a[y+5:y+35, x+15:x+20, :3] = (55, 44, 30)
        a[glyphs[0], :3] = 128
    else:
        raise ValueError(case)
    return a


def create(out, case):
    glyphs = (glyph_line(9, 150, 143), glyph_line(11, 150, 198))
    out.mkdir(parents=True, exist_ok=False)
    with (out/'frames.raw').open('wb') as f:
        for i in range(N):
            f.write(render(case, i, glyphs).tobytes())
    with (out/'timestamps.csv').open('w', newline='') as f:
        c = csv.writer(f)
        c.writerow(['index', 'qpc'])
        c.writerows((i, 1000*i) for i in range(N))
    m = dict(width=W, height=H, frames=N, layout='RGBA8', scene=case,
             frame_sha256=digest(out/'frames.raw'), fixture_sha256=digest(Path(__file__)))
    (out/'source.json').write_text(json.dumps(m, indent=2))
    return m


def score(source, case, factor):
    m = json.loads((source/'source.json').read_text())
    if (m['frame_sha256'] != digest(source/'frames.raw') or
            m['fixture_sha256'] != digest(Path(__file__))):
        raise ValueError('Source fixture identity changed')
    w, h, n = m['width'], m['height'], m['frames']
    def load(p):
        count, remainder = divmod(p.stat().st_size, w*h*4)
        if not count or remainder:
            raise ValueError('Partial source/prediction image')
        return np.memmap(p, dtype='u1', mode='r', shape=(count, h, w, 4))
    refs, preds = load(source/'frames.raw'), load(case/'predictions.raw')
    if len(refs) != n:
        raise ValueError('Source frame count mismatch')
    with (case/'predictions.csv').open(encoding='utf-8-sig', newline='') as f:
        groups = validate_manifest(list(csv.DictReader(f)), n, factor, len(preds))
    groups, excluded = select_uniform_groups(groups, n, source/'timestamps.csv', 0)
    if excluded:
        raise ValueError('Uniform analytic references cannot contain excluded groups')
    def rgb(frame):
        return frame[..., :3].astype(np.float32)/255
    rows = []
    for (left, right), items in groups:
        a, b = rgb(refs[left]), rgb(refs[right])
        changed = np.max(abs(a-b), axis=-1) > .025
        for target, idx, row in items:
            ref, pred = rgb(refs[target]), rgb(preds[idx])
            error = abs(pred-ref)
            entry = dict(left=left, right=right, target=target,
                         event_pair=m['scene'].startswith('flat-state') and left < 5 <= right,
                         changed_pixels=int(changed.sum()), frame_mae=float(error.mean(dtype=np.float64)),
                         changed_mae=float(error[changed].mean(dtype=np.float64)) if changed.any() else None,
                         outside_mae=float(error[~changed].mean(dtype=np.float64)) if (~changed).any() else None)
            if entry['event_pair']:
                entry['source_state_a_mae'] = float(abs(pred-a)[changed].mean(dtype=np.float64))
                entry['source_state_b_mae'] = float(abs(pred-b)[changed].mean(dtype=np.float64))
                entry['nearest_source_state_mae'] = entry['source_state_a_mae' if 2*(target-left) < right-left else 'source_state_b_mae']
            rows.append(entry)
    output = dict(source_sha256=m['frame_sha256'], prediction_sha256=digest(case/'predictions.raw'),
                  predictions_manifest_sha256=digest(case/'predictions.csv'), factor=factor, rows=rows)
    (case/'menu-state-score.json').write_text(json.dumps(output, indent=2, allow_nan=False))
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    create_parser = sub.add_parser('create')
    create_parser.add_argument('--out', type=Path, required=True)
    create_parser.add_argument('--scene', choices=CASES, required=True)
    score_parser = sub.add_parser('score')
    score_parser.add_argument('--source', type=Path, required=True)
    score_parser.add_argument('--case', type=Path, required=True)
    score_parser.add_argument('--factor', type=int, choices=range(2, 7), required=True)
    args = parser.parse_args()
    for name in ('out', 'source', 'case'):
        if hasattr(args, name):
            value = getattr(args, name).resolve()
            if not value.is_relative_to(ROOT/'tmp'):
                parser.error('Use project tmp')
            setattr(args, name, value)
    if args.command == 'create':
        print(json.dumps(create(args.out, args.scene)))
    else:
        result = score(args.source, args.case, args.factor)
        print(json.dumps(result['rows']))


if __name__ == '__main__':
    main()
