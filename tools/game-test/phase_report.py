"""Join DEV phase samples to same-session Streamline and corrected display events."""
from collections import defaultdict
import hashlib
from pathlib import Path
import re

import numpy as np

from fg_timing import etw_int
from phase_capture import validate_batch
from static_capture import ROOT, read, sha


def _rgb(frame, fmt):
    if fmt == 24:
        return np.stack([(frame >> b) & 1023 for b in (0, 10, 20)], axis=-1).astype(np.float32) / 1023
    a = frame[:, :, :3].astype(np.float32)
    if not np.isfinite(a).all():
        raise ValueError('Nonfinite phase samples')
    if fmt == 10:
        return a
    return (a[:, :, ::-1] if fmt == 87 else a) / 255


def _model(h):
    if h.get('NativeDLSSG') == 1:
        return 'DLSS-G'
    if h.get('NativeDLSSG') == 0 and h.get('ColorOnly') == 1:
        return 'VFG'
    if h.get('NativeDLSSG') == 0 and h.get('ColorOnly') == 0 and h.get('FeatureBound'):
        return 'XeSS-FG'
    return None


def _inspect(meta, raw, host, screens):
    data = meta['capture']
    validate_batch(data, meta['requested'], meta['roi'])
    if (data['phase'] != 'ready' or data['capture_id'] != meta['capture_id']
            or meta['arm']['capture_id'] != meta['capture_id'] or meta['arm']['phase'] != 'recording'
            or meta['cancel']['capture_id'] != meta['capture_id'] or meta['cancel']['pending']
            or meta['cancel']['phase'] != 'cancelled' or raw.resolve(strict=True) != raw
            or data['planes'] * data['plane_bytes'] != meta['raw_bytes'] or raw.stat().st_size != meta['raw_bytes']
            or len(meta['plane_sha256']) != data['planes'] or sha(raw) != meta['raw_sha256']):
        raise ValueError('Phase evidence incomplete')
    fmt = data['format']
    shape = (data['planes'], 96, 192)
    mem = np.memmap(raw, mode='r', dtype={10: '<f2', 24: '<u4', 28: 'u1', 87: 'u1'}[fmt],
                    shape=shape if fmt == 24 else (*shape, 4))
    frames = []
    for i, digest in enumerate(meta['plane_sha256']):
        if hashlib.sha256(mem[i]).hexdigest() != digest:
            raise ValueError('Plane hash mismatch')
        frames.append(_rgb(mem[i], fmt))
    groups = []
    for r in data['records']:
        n, first = r['count'], r['first']
        key = r['epoch'], r['sequence']
        h = host[key][0] if len(host[key]) == 1 else None
        g = screens[key][0] if len(screens[key]) == 1 else None
        match = bool(h and g and meta['start'] <= h['host_qpc'] < meta['end']
                     and h.get('Token') == g['token'] and h.get('Confirmed') == 1
                     and h.get('Stage') == 'present' and h.get('Result') == 0
                     and h.get('Reported') == len(g['screens']) == n + 1
                     and h.get('RecordedMask') == r['mask'] and h.get('RequestedPhases') == n
                     and h.get('Evaluations') == n
                     and all(h.get(k) == 0 for k in ('Rejected', 'Incomplete', 'Disabled', 'Reset')))
        prev = groups[-1] if groups and groups[-1]['sequence'] + 1 == r['sequence'] else None
        order = ([prev['first']] if prev else []) + list(range(first + 1, first + n + 1)) + [first]
        diffs = []
        for a, b in zip(order, order[1:]):
            d = np.abs(frames[b] - frames[a])
            diffs.append(dict(planes=[a, b], identical=bool(np.array_equal(frames[a], frames[b])),
                              rgb_mean_abs=float(d.mean()), changed_fraction=float(np.any(d != 0, axis=2).mean())))
        groups.append(dict(**r, host_candidates=len(host[key]), display_candidates=len(screens[key]),
                           model=_model(h) if h else None, token=h.get('Token') if h else None,
                           exact_group=match, scan_qpc=g['screens'] if match else None,
                           previous_base=prev['first'] if prev else None,
                           both_groups_confirmed=bool(match and prev and prev['exact_group']),
                           plane_order=order, adjacent=diffs,
                           endpoints_identical=bool(np.array_equal(frames[order[0]], frames[first])) if prev else None,
                           repeats_current=[i for i in range(1, n + 1) if np.array_equal(frames[first + i], frames[first])],
                           repeats_previous=[i for i in range(1, n + 1)
                                             if np.array_equal(frames[first + i], frames[order[0]])] if prev else None))
    return dict(roi=[data['x'], data['y'], 192, 96], format=fmt, raw_sha256=meta['raw_sha256'],
                display_confirmed=sum(g['exact_group'] for g in groups),
                comparable_pairs=sum(g['both_groups_confirmed'] for g in groups),
                groups=groups), frames


def _sheet(report, frames):
    from PIL import Image, ImageDraw
    groups = report['groups']
    canvas = Image.new('RGB', ((2 + max(g['count'] for g in groups)) * 194, len(groups) * 118))
    draw = ImageDraw.Draw(canvas)
    for j, g in enumerate(groups):
        for k, plane in enumerate(g['plane_order'], int(g['previous_base'] is None)):
            label = 'prev B' if k == 0 else 'B' if plane == g['first'] else 'I' + str(k)
            a = frames[plane]
            if report['format'] == 10:
                a = np.maximum(0, a)
                a = np.power(a/(1+a), 1/2.2)
            x, y = k * 194, j * 118
            image = Image.fromarray(np.rint(np.clip(a, 0, 1) * 255).astype('u1'))
            canvas.paste(image, (x, y))
            draw.text((x + 2, y + 98), f"{g['sequence']}  {label}  {'ETW' if g['exact_group'] else '?'}", fill='white')
    return canvas


def attach_guides(report, trace, receipt):
    """Attach optional resource records. Never infer a display from a guide read."""
    if (not trace['valid'] or report['pid'] != trace['pid'] or trace['pid'] != receipt['pid']
            or receipt['qpc_frequency'] != trace['qpc_frequency'] or receipt['etl_sha256'] != report['etl_sha256']):
        raise ValueError('Phase and scene trace identities differ')
    by_source, by_output = defaultdict(list), defaultdict(list)
    output_keys = ('Output', 'OutputDevice', 'OutputView', 'OutputGeneration')

    def output(fields):
        return tuple(etw_int(fields.get(name)) for name in output_keys)

    for event in trace['scene_events']:
        if not receipt['start_qpc'] <= event['qpc'] <= receipt['end_qpc']:
            continue
        fields = event['fields']
        if event['task'] == 'SceneConsumer':
            by_output[output(fields), etw_int(fields['Sequence'])].append(event)
        else:
            prefix = 'Source' if event['task'] == 'AmdFlowDx11NrUse' else ''
            by_source[etw_int(fields[prefix+'Epoch']), etw_int(fields[prefix+'Sequence'])].append(event)

    for period in report['periods'].values():
        for group in period['groups']:
            sequence = group['sequence']
            records = by_source.get((group['epoch'], sequence), [])
            # The DX11 NR receipt carries both the source epoch and the physical
            # output identity. The scene epoch belongs to the output, not FG.
            owners = {output(e['fields']) for e in records if e['task'] == 'AmdFlowDx11NrUse'}
            consumers = []
            if len(owners) == 1:
                owner, = owners
                consumers = by_output.get((owner, sequence), [])
            group['guide_events'] = records
            group['scene_consumers'] = [e['fields'] for e in consumers]


def analyze(out, events, timing, *, etl_sha256, periods_sha256, preview=None):
    """Use the same loss-checked PID-filtered events passed to reflex_timing.analyze.

    The caller supplies hashes taken at decode, before review closure. Optional
    preview(name, image) consumes a local in-memory contact sheet.
    """
    out = Path(out).absolute()
    if out.resolve(strict=True) != out or not out.is_relative_to(ROOT / 'tmp'):
        raise ValueError('Unexpected evidence directory')
    owner = read(out / 'owned-process.json')
    guard = read(out / 'guard-complete.json')
    receipt = read(out / 'vfg-capture-receipt.json')
    if (not all(guard[k] for k in ('verified', 'collectors_stopped', 'owned_process_exited'))
            or read(out / 'capture-complete.json') != dict(pid=owner['pid'], completed=True)
            or any(owner[k] != receipt[k] for k in ('pid', 'hwnd', 'created', 'path'))
            or not receipt['stopped'] or receipt['etl_sha256'] != etl_sha256
            or timing['qpc_frequency'] != receipt['qpc_frequency'] or sha(out / 'periods.json') != periods_sha256):
        raise ValueError('Session evidence mismatch')
    host, screens = defaultdict(list), defaultdict(list)
    # The ETW session starts before the QPC receipt and stops after it.
    # Keep the owner's complete groups inside that interval only.
    excluded_events = excluded_groups = 0
    for e in events:
        if e['name'] == 'StandaloneXeFGStreamline':
            if e['pid'] != owner['pid']:
                raise ValueError('Streamline event outside capture')
            if not receipt['start_qpc'] <= e['qpc'] <= receipt['end_qpc']:
                excluded_events += 1
                continue
            h = e['properties']
            host[h.get('Epoch'), h.get('Sequence')].append(dict(h, host_qpc=e['qpc']))
    for g in timing['groups']:
        if not all(receipt['start_qpc'] <= q <= receipt['end_qpc'] for q in g['screens']):
            excluded_groups += 1
            continue
        screens[g.get('epoch'), g.get('sequence')].append(g)
    report = dict(pid=owner['pid'], etl_sha256=etl_sha256, periods_sha256=periods_sha256,
                  excluded_events=excluded_events, excluded_groups=excluded_groups, periods={})
    for p in read(out / 'periods.json'):
        if p.get('probe') != 'phases':
            continue
        name = p['name']
        if (not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]{0,63}_phases', name)
                or name not in timing['periods'] or name in report['periods']
                or not receipt['start_qpc'] <= p['start'] < p['end'] <= receipt['end_qpc']):
            raise ValueError('Invalid phase period')
        path = out / (name + '.json')
        meta = read(path)
        if (not meta['complete'] or sha(path) != p['receipt_sha256']
                or any(meta[k] != p[k] for k in ('name', 'capture_id', 'inputs', 'settings', 'start', 'end'))
                or any(str(meta[k]) != str(owner[k]) for k in ('pid', 'hwnd', 'created'))):
            raise ValueError('Phase identity mismatch')
        result, frames = _inspect(meta, out / 'capture-review' / name / 'planes.raw', host, screens)
        report['periods'][name] = result
        if preview is not None:
            preview(name, _sheet(result, frames))
    if not report['periods']:
        raise ValueError('No matching phase data')
    return report
