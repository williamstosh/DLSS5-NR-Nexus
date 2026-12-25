"""Score actual partial HUD color motion and unrelated world edges from retained GPU outputs."""
import argparse
import csv
import json
from pathlib import Path

import numpy as np

import fg_quality_hud as fixture
from fg_quality_manifest import validate_manifest, select_uniform_groups


def analyze(source, case, factor):
    source, case = (Path(x).resolve(strict=True) for x in (source, case))
    if any(not x.is_relative_to(fixture.ROOT / 'tmp') for x in (source, case)):
        raise ValueError('Use project tmp')
    m = json.loads((source / 'source.json').read_text(encoding='utf8'))
    previous = json.loads((case / 'hud-score.json').read_text(encoding='utf8'))
    if m['schema'] != 'nexus-fg-hud-analytic/1' or m['control']:
        raise ValueError('Partial-HUD scores require the actual rendered HUD fixture')
    hashes = {key: fixture.digest(path) for key, path in (
        ('source_sha256', source / 'frames.raw'), ('prediction_sha256', case / 'predictions.raw'),
        ('manifest_sha256', case / 'predictions.csv'))}
    if (previous['schema'] != 'nexus-fg-hud-score/1' or previous['factor'] != factor
            or hashes['source_sha256'] != m['frame_sha256']
            or m['fixture_sha256'] != fixture.digest(Path(fixture.__file__))
            or any(previous[key] != value for key, value in hashes.items())):
        raise ValueError('Original fixture or complete prediction receipt changed')
    w, h, n, layout = (m[k] for k in ('width', 'height', 'frames', 'layout'))
    if layout not in ('RGBA8', 'RGB10A2'):
        raise ValueError('Unsupported fixture layout')
    dtype, shape = ((np.dtype('u1'), (h,w,4)) if layout == 'RGBA8' else (np.dtype('<u4'), (h,w)))

    def images(path):
        stride = int(np.prod(shape)) * dtype.itemsize
        count, rest = divmod(path.stat().st_size, stride)
        if rest:
            raise ValueError('Partial frame')
        return np.memmap(path, dtype=dtype, mode='r', shape=(count,*shape))

    def rgb(image):
        if layout == 'RGBA8':
            return image[...,:3].astype(np.float32)/255
        return np.stack([(image >> shift)&1023 for shift in (0,10,20)], axis=-1).astype(np.float32)/1023

    def mean(values):
        return float(np.mean(values, dtype=np.float64)) if values.size else None

    refs = images(source / 'frames.raw')
    pred = images(case / 'predictions.raw')
    if len(refs) != n:
        raise ValueError('Source frame count changed')
    with (case / 'predictions.csv').open(encoding='utf-8-sig',newline='') as f:
        groups = validate_manifest(list(csv.DictReader(f)), n, factor, len(pred))
    groups, excluded = select_uniform_groups(groups,n,source/'timestamps.csv',0)
    if excluded:
        raise ValueError('Analytic HUD timestamps must be uniform')
    _, alpha = fixture.hud(w,h)
    partial = (alpha > .10) & (alpha < .85)
    strong = alpha >= .85
    world = ~fixture.dilation(alpha > .08, int(np.ceil(8*factor*w/512))+2)
    rows = []
    for (left,right), items in groups:
        prior = None
        for target,index,_ in items:
            a, b = rgb(refs[target]), rgb(pred[index])
            err = np.abs(a-b)
            edge = world[:,:-1] & (np.max(np.abs(a[:,1:]-a[:,:-1]),axis=-1) > .03)
            row = {'left':left,'right':right,'target':target,'semi_mae':mean(err[partial]),
                   'opaque_mae':mean(err[strong]),'world_edge_mae':mean(err[:,:-1][edge]),
                   'semi_n':int(partial.sum()),'world_edge_n':int(edge.sum()),
                   'semi_temporal_change_mae':None,'semi_motion_ref_mae':None,'semi_motion_pred_mae':None}
            if prior is not None:
                reference_change, predicted_change = a-prior[0], b-prior[1]
                moving = partial & (np.mean(np.abs(reference_change),axis=-1) > .003)
                row.update(semi_temporal_change_mae=mean(np.abs(predicted_change-reference_change)[moving]),
                           semi_motion_ref_mae=mean(np.abs(reference_change)[moving]),
                           semi_motion_pred_mae=mean(np.abs(predicted_change)[moving]))
            prior = a,b
            rows.append(row)
    summary = {k: mean(np.array([r[k] for r in rows if r[k] is not None]))
               for k in rows[0] if k not in ('left','right','target')}
    return {'schema':'nexus-fg-hud-alpha-score/1', **hashes, 'factor':factor,
            'frames':len(rows),'summary':summary,'rows':rows}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--source',type=Path,required=True)
    p.add_argument('--case',type=Path,required=True)
    p.add_argument('--factor',type=int,required=True)
    args = p.parse_args()
    result = analyze(args.source,args.case,args.factor)
    out = args.case.resolve(strict=True) / 'hud-alpha-score.json'
    out.write_text(json.dumps(result,indent=2,allow_nan=False),encoding='utf8')
    print(json.dumps(result['summary'],indent=2,allow_nan=False))


if __name__ == '__main__':
    main()
