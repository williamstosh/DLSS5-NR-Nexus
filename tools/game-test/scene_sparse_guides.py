"""Join a protected DX11 Scene Feed capture with its actual SDK reads and retired GPU patches."""
import argparse
from collections import Counter, defaultdict
import json
import os
from pathlib import Path
import subprocess
import sys

import numpy as np

import fg_timing
import runner
from scene_feed_capture import verify_dx11
from scene_feed_performance import verified_capture
from static_capture import ROOT, read

sys.path.insert(0, str(ROOT / 'tools'))
from project_temp import project_temporary_directory


def patch(folder, plane, fmt, dtype, channels, region):
    x, y, width, height = region
    left, top = x - plane['x'], y - plane['y']
    if (plane['format'] != fmt or plane['row_pitch'] != plane['width'] * channels * np.dtype(dtype).itemsize
            or left < 0 or top < 0 or left + width > plane['width'] or top + height > plane['height']):
        raise ValueError('Source format or crop does not cover the sampled guide patch')
    values = np.memmap(folder / plane['file'], dtype=dtype, mode='r', shape=(plane['height'], plane['width'], channels))
    return values[top:top + height, left:left + width].copy().reshape(-1, channels)


def unique(rows, **criteria):
    matches = [row for row in rows if all(row.get(key) == value for key, value in criteria.items())]
    return matches[0] if len(matches) == 1 else None


def receipt(row):
    return {key: value for key, value in row.items() if key != 'Pixels'} if row else None


def retired(row):
    return bool(row and 0 < row['FenceValue'] <= row['Completed'] < 2**64 - 1)


def source_pixels(folder, raw, decoded, region):
    packed = patch(folder, raw, 11, '<u2', 4, region)[:, :2]
    decoded_uv = patch(folder, decoded['motion_plane'], 34, '<f2', 2, region)
    mask = patch(folder, decoded['coverage_plane'], 62, 'u1', 1, region)[:, 0]
    masks = dict(written=packed[:, 0] != 0, written_zero=(packed == 32767).all(axis=1), camera=mask == 1, unknown=mask == 0)
    counts = {k: int(v.sum()) for k, v in masks.items()}
    counts.update(clear=len(mask) - counts['written'], invalid_mask=int(np.count_nonzero(mask > 2)),
                  wrong_written_mask=int(np.count_nonzero((mask == 2) != masks['written'])),
                  wrong_zero_decode=int(np.count_nonzero(masks['written_zero'] & (decoded_uv != 0).any(axis=1))))
    return packed, decoded_uv, mask, masks, counts


def join_frame(folder, source, events):
    seq, epoch = source['frame'], int(source['stream'])
    report = dict(frame=seq, stream=epoch, source_pass=source['pass'], source_qpc=source['qpc'],
                  shader=source['shader'], sr=None, transfers=[])
    report['consumers'] = [r for r in events['SceneConsumer'] if r['Epoch'] == epoch and r['OutputGeneration'] == epoch]
    decoded = source.get('decoded')
    raw = unique(source['candidates'], slot=3, format=11)
    if not raw or not decoded or decoded['type'] != 'ue4':
        return dict(report, missing='ue4_decode_or_rgba16_source')
    report.update(source_resource=raw['id'], decoded=decoded)
    # A pooled t3 can include pixels outside the active decoded rectangle.
    # Count all captured codes, but compare the mask only where it was decoded.
    keys = ('x', 'y', 'width', 'height')
    decoded_region = tuple(decoded['coverage_plane'][k] for k in keys)
    _, uv, coverage, _, totals = source_pixels(folder, raw, decoded, decoded_region)
    totals['camera_nonzero'] = int(np.count_nonzero((coverage == 1) & (uv != 0).any(axis=1)))
    crop = tuple(raw[k] for k in keys)
    if crop != decoded_region:
        full = patch(folder, raw, 11, '<u2', 4, crop)[:, :2]
        totals.update(written=int(np.count_nonzero(full[:, 0])),
                      written_zero=int(np.count_nonzero((full == 32767).all(axis=1))),
                      clear=int(np.count_nonzero(full[:, 0] == 0)))
    report['source_crop'] = dict(zip(keys, crop), pixels=raw['width'] * raw['height'],
                                 decoded_pixels=len(coverage), counts=totals)
    sr_events = [r for r in events['SceneSparseSrEvaluate'] if r['SceneEpoch'] == epoch and r['Pass'] == source['pass']]
    report['sr'] = unique(sr_events, Motion11=decoded['motion'], Depth11=decoded['depth'])
    report['sr_fields'] = dict(motion=unique(sr_events, Motion11=decoded['motion']),
                               depth=unique(sr_events, Depth11=decoded['depth']))
    report['depth_transfers'] = [r for r in events['SceneSparseTransfer']
                                 if r['Depth11'] == decoded['depth'] and r.get('Depth12')]
    for transfer in events['SceneSparseTransfer']:
        if (transfer['Motion11'], transfer['Coverage11']) != (decoded['motion'], decoded['coverage']):
            continue
        key = dict(Epoch=transfer['Epoch'], Fence=transfer['Fence'], FenceValue=transfer['FenceValue'])
        frame = dict(transfer=transfer, depth_from_decode=transfer['Depth11'] == decoded['depth'],
                     nr=[], fg=None, tag_sample=None, normalized=None)
        report['transfers'].append(frame)
        sample = unique(events['SceneSparsePixels'], **key, Motion12=transfer['Motion12'],
                        Coverage12=transfer['Coverage12'])
        if not retired(sample):
            frame['missing'] = 'unique_retired_normalization'
            continue
        motion = sample['NormalizedMotion']
        frame['normalized'] = receipt(sample)
        for nr in events['StandaloneXeFGNrEvaluate']:
            if nr['Epoch'] != transfer['Epoch'] or nr['BoundMotion'] != motion or not nr['DX11Bridge']:
                continue
            copy = unique(events['StandaloneXeFGNrCopy11'], Epoch=nr['Epoch'], BridgeFence=nr['BridgeFence'],
                          BridgeValue=nr['BridgeValue'], SrCapture=nr['SrCapture'])
            frame['nr'].append(dict(evaluate=nr, copy=copy,
                                    written=bool(nr['Accepted'] and copy and copy['Completed'] and copy['OutputReady']
                                                 and copy['PassMask'] & (1 << nr['Pass']))))
        fg = frame['fg'] = unique(events['StandaloneXeFGGuideAccepted'], Epoch=transfer['Epoch'], InputMotion=motion,
                                  GuideFence=transfer['Fence'], GuideFenceValue=transfer['FenceValue'])
        region = tuple(sample[k] for k in ('Left', 'Top', 'Width', 'Height'))
        raster = (sample.get('RasterWidth'), sample.get('RasterHeight'))
        if raster == (None, None):
            raster = (3840, 2160)  # Original DEV fixed-view recordings.
        if (region[2:] != (64, 16) or (decoded['width'], decoded['height']) != raster
                or min(region[:2]) < 0 or region[0] + region[2] > raster[0] or region[1] + region[3] > raster[1]):
            frame['missing'] = 'same_raster'
            continue
        if any(region[i] < decoded_region[i] or region[i] + region[i + 2] > decoded_region[i] + decoded_region[i + 2]
               for i in (0, 1)):
            frame['missing'] = 'patch_outside_crop'
            continue
        packed, decoded_uv, mask, masks, counts = source_pixels(folder, raw, decoded, region)
        frame['counts'] = counts
        n = len(mask)
        payload = bytes.fromhex(sample['Pixels'])
        if len(payload) != 9 * n:
            raise ValueError('Incorrect normalization patch size')
        original, normalized = np.frombuffer(payload, '<f2', count=4 * n).reshape(2, n, 2)
        coverage = np.frombuffer(payload, 'u1', offset=8 * n)
        counts.update(changed_mask=int(np.count_nonzero(coverage != mask)),
                      changed_import=int(np.count_nonzero((original != decoded_uv).any(axis=1))),
                      changed_supplied=int(np.count_nonzero((mask != 0) & (normalized != decoded_uv).any(axis=1))),
                      filled_unknown=int(np.count_nonzero(masks['unknown'] & (normalized != 0).any(axis=1))),
                      camera_nonzero=int(np.count_nonzero(masks['camera'] & (normalized != 0).any(axis=1))),
                      nonfinite=int(np.count_nonzero(~np.isfinite(normalized).all(axis=1))))
        examples = frame['examples'] = {}
        for name, selection in masks.items():
            if not selection.any():
                continue
            moving = selection & (normalized != 0).any(axis=1)
            i = int(np.argmax(moving if moving.any() else selection))
            examples[name] = dict(index=i, x=region[0] + i % region[2], y=region[1] + i // region[2],
                                  raw_rg=packed[i].tolist(), coverage=int(mask[i]),
                                  decoded_uv=decoded_uv[i].tolist(), normalized_uv=normalized[i].tolist())
        # A tagged target-resolution guide can be foreground dilated. Report
        # those differences separately from preservation at normalization.
        if not fg:
            continue
        tagged = unique(events['StandaloneXeFGGuidePixels'], **{k: fg[k] for k in (
            'Epoch', 'Context', 'PresentId', 'ColorVersion', 'GuideFence', 'GuideFenceValue')},
            TagFence=fg['Fence'], TagFenceValue=fg['FenceValue'],
            **{k: sample[k] for k in ('Left', 'Top', 'Width', 'Height')})
        if not tagged or not 0 < tagged['TagFenceValue'] <= tagged['Completed'] < 2**64 - 1:
            continue
        fields = frame['tag_fields'] = {}
        for kind in ('Motion', 'Depth'):
            match = (all(fg[k] and tagged[k] == fg[k] for k in ('Input' + kind, 'Tagged' + kind))
                     and (fg.get(kind + 'Width', raster[0]), fg.get(kind + 'Height', raster[1])) == raster)
            fields[kind.lower()] = receipt(tagged) if match else None
        if all(fields.values()):
            frame['tag_sample'] = receipt(tagged)
        payload = bytes.fromhex(tagged['Pixels'])
        if len(payload) != 10 * n:
            raise ValueError('Incorrect tagged patch size')
        if fields['depth']:
            depth = np.frombuffer(payload, '<f2', offset=8 * n)
            finite = depth[np.isfinite(depth)]
            frame['tagged_depth'] = dict(finite=len(finite), nonfinite=n - len(finite),
                                         min=float(finite.min()) if len(finite) else None,
                                         max=float(finite.max()) if len(finite) else None)
        if not fields['motion']:
            continue
        ingress, sdk = np.frombuffer(payload, '<f2', count=4 * n).reshape(2, n, 2)
        counts['changed_ingress'] = int(np.count_nonzero((ingress != normalized).any(axis=1)))
        counts['tagged_nonfinite'] = int(np.count_nonzero(~np.isfinite(sdk).all(axis=1)))
        counts['tagged_unchanged'] = {
            k: int(np.count_nonzero(v & (sdk == normalized).all(axis=1))) for k, v in masks.items()}
        for item in examples.values():
            i = item['index']
            item.update(ingress_uv=ingress[i].tolist(), tagged_uv=sdk[i].tolist())
    return report


def index_events(rows, trace):
    by_frame = defaultdict(lambda: defaultdict(list))
    for row in rows:
        if row['pid'] != trace['pid'] or not trace['start_qpc'] <= row['qpc'] <= trace['end_qpc']:
            continue
        fields = row['fields']
        if not fields.get('Sequence'):
            continue
        event = dict(qpc=row['qpc'])
        for key, value in fields.items():
            if key == 'Pixels':
                event[key] = value
            elif value in ('true', 'false'):
                event[key] = value == 'true'
            else:
                try:
                    event[key] = fg_timing.etw_int(value)
                except ValueError:
                    event[key] = value
        by_frame[event['Sequence']][row['task']].append(event)
    return by_frame


def reduce(run, reader):
    out, owner, trace, data, etl = verified_capture(run, 'sparse_guides')
    reader = reader.resolve(strict=True)
    if runner.sha(etl) != trace['etl_sha256']:
        raise ValueError('ETL hash differs from its capture receipt')
    with project_temporary_directory() as temp:
        xml = Path(temp) / 'trace.xml'
        subprocess.run([str(reader), str(etl), str(owner['pid']), str(xml)], check=True, timeout=120,
                       cwd=temp, env=dict(os.environ, TMP=temp, TEMP=temp, TMPDIR=temp),
                       creationflags=subprocess.CREATE_NO_WINDOW)
        parsed = fg_timing.read_vfg_trace(xml, owner['pid'], include_scene=True)
    if (not parsed['valid'] or parsed['session'] != trace['session']
            or parsed['qpc_frequency'] != trace['qpc_frequency']):
        raise ValueError('ETW loss or session mismatch')
    indexed = index_events(parsed['scene_events'], trace)
    report = dict(schema='scene-sparse-guides/1', identity=owner, plan=data['plan'], trace=data['trace'],
                  etl_reader_sha256=runner.sha(reader), frames=[])
    for sample in data['samples']:
        folder = etl.parent / sample['name']
        if (not sample['complete'] or folder.parent != etl.parent or folder.resolve(strict=True) != folder
                or sample['frames'] != verify_dx11(folder, data['plan']['options'])):
            raise ValueError('Captured frame metadata or resource bytes changed')
        for frame in sample['frames']:
            if not trace['start_qpc'] <= frame['qpc'] <= trace['end_qpc']:
                raise ValueError('Source pass outside ETL window')
            joined = join_frame(folder, read(folder / frame['file']), indexed[frame['frame']])
            report['frames'].append(dict(sample=sample['name'], evidence=frame, **joined))
    report['events'] = dict(Counter(row['task'] for row in parsed['scene_events']))
    runner.dump(out / 'scene-sparse-guides.json', report)
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    parser.add_argument('--reader', type=Path, default=ROOT / '.local/game-test/read-vfg-etl.exe')
    args = parser.parse_args()
    result = reduce(args.run, args.reader)
    print(json.dumps(dict(events=result['events'], frames=len(result['frames']),
                          report=str(args.run / 'scene-sparse-guides.json')), indent=2))
