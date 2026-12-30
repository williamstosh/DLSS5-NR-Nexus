"""Offline pacing, learning and stutter evidence from existing Scene Feed captures."""
import argparse
from bisect import bisect_right
from collections import Counter, defaultdict
import configparser
import json
from math import ceil, isfinite
from operator import itemgetter
import os
from pathlib import Path
import re
from statistics import median
import subprocess
import sys

import bridge_metrics
import fg_timing
import runner
import scene_feed_performance as performance
from static_capture import ROOT, read

sys.path.insert(0, str(ROOT / 'tools'))
from project_temp import project_temporary_directory


def distribution(values):
    ordered = sorted(values)
    if not ordered:
        return None
    return dict(n=len(ordered), max_ms=ordered[-1], **{
        key: ordered[ceil(len(ordered) * rank / 1000) - 1]
        for key, rank in (('p50_ms', 500), ('p95_ms', 950), ('p99_ms', 990), ('p999_ms', 999))})


def cadence(runs, hz, threshold, events, windows):
    """An interval counts once, even if several stages or ETW events overlap it."""
    gaps, stalls, markers, durations = [], [], Counter(), Counter()
    stages, stage_durations = Counter(), Counter()
    for stamps in runs:
        for a, b in zip(stamps, stamps[1:]):
            if b <= a:
                return dict(reason='nonmonotonic_clock')
            ms = (b - a) * 1000 / hz
            gaps.append(ms)
            if ms <= threshold:
                continue
            lo, hi = (bisect_right(events, t, key=itemgetter(0)) for t in (a, b))
            tags = Counter(row[1] for row in events[lo:hi])
            overlap = [w for w in windows if w['start'] < b and a < w['end']]
            tags.update('window/' + w['name'] for w in overlap)
            kinds = {w['kind'] for w in overlap}
            stages.update(kinds)
            stage_durations.update({kind: ms for kind in kinds})
            markers.update(tags.keys())
            durations.update({tag: ms for tag in tags})
            stalls.append(dict(start=a, end=b, ms=ms, events=dict(tags)))
    if not gaps:
        return None
    total = sum(g['ms'] for g in stalls)
    return dict(**distribution(gaps), fps=bridge_metrics._cadence(runs, hz)['fps'],
                stutters=len(stalls), stutter_ms=total, excess_ms=total - threshold * len(stalls),
                stutters_by_event=dict(markers), stutter_ms_by_event=dict(durations),
                stutters_by_stage=dict(stages), stutter_ms_by_stage=dict(stage_durations), intervals=stalls)


def hardware(rows, end, hz, measure):
    # H and O are different clocks. An OS-only receipt breaks a run of H intervals.
    runs, clocks, planes = [[]], Counter(), set()
    process, os_runs = [], [[]]
    for p in rows:
        process.append(p.start)
        if p.outcome != 'S' or not p.displays:
            if p.outcome != 'D' or p.displays:
                runs.append([])
                os_runs.append([])
            continue
        for d in p.displays:
            if d.stamp >= end:
                continue
            clocks[('H' if d.hardware else 'O') + d.role] += 1
            if d.plane != (-1, -1):
                planes.add(d.plane)
            os_runs[-1].append((d, p.start))
            if d.hardware:
                runs[-1].append((d, p.start))
            else:
                runs.append([])
    info = dict(receipts=dict(clocks), output_present=measure([process]),
                outcomes=dict(Counter(p.outcome for p in rows)))
    if len(planes) > 1 or (-2, -2) in planes:
        return dict(info, reason='ambiguous_plane')
    os_check, os_content, _ = bridge_metrics._common_clock([(0, end - 1, r) for r in os_runs], False, hz)
    info.update(os_issues=os_check['issues'], os_content=None if os_check['issues'] else measure(os_content))
    selected = [(0, end - 1, run) for run in runs if run]
    check, content, bases = bridge_metrics._common_clock(selected, True, hz)
    if check['issues']:
        return dict(info, reason='invalid_hardware_clock', issues=check['issues'])
    validation = bridge_metrics._hardware_rate(runs, hz, {})
    if validation['reason']:
        return dict(info, reason=validation['reason'])
    info.update(hardware_content=measure(content),
                hardware_base=measure(bases) if not clocks['HU'] else None,
                present_to_hardware=distribution((d.stamp - t) * 1000 / hz for run in runs for d, t in run),
                complete=not any(key.startswith('O') for key in clocks) and len(os_runs) == 1)
    return info


def motion(events, start, end, hz, seed=None, consumers=()):
    """A saved reading is a prediction. Only an independent proof can score it."""
    counts, decisions, active = Counter(), [], {}
    readings = defaultdict(lambda: defaultdict(list))
    for event in events:
        if event['task'] != 'SceneMotionReading':
            continue
        f = event['fields']
        t, begin = int(f['ObservedQpc']), int(f['StartQpc'])
        if not start <= t < end:
            continue
        if not 0 < begin <= t:
            raise ValueError('Invalid SceneMotionReading clock')
        action, hint = f['Event'], f['Hint']
        counts[action + '/' + hint] += 1
        key = (event['pid'], begin, f['Layout'], f['Format'], f['Turned'], hint)
        sequence = readings[key[:2]][key[2:]]
        if action == 'start':
            active[key] = action
            continue
        if action not in ('direct', 'lost', 'proven'):
            continue
        expected, best = int(f['Expected']), int(f['Best'])
        previous = active.get(key)
        active[key] = action
        proven = (action == 'proven' and previous == 'start'
                    and f['FlipKnown'] in ('1', 'true') and f['ByMovers'] in ('0', 'false'))
        layout = f"{int(f['Layout']):016x}"
        # A process-local stream, a persisted hint and a proven direct lookup
        # are distinct. A folder name cannot establish a cold or warm run.
        phase = None
        if action == 'direct':
            phase = 'direct_' + hint
        elif proven:
            if hint in ('local', 'config', 'database', 'stream'):
                phase = hint + '_recheck'
            elif seed is False and hint in ('none', 'engine'):
                phase = 'unseeded_learning'
        decisions.append(dict(event=action, hint=hint, previous=previous, layout=layout, phase=phase,
                              independently_proven=proven,
                              turned=f['Turned'] in ('1', 'true'),
                              format=int(f['Format']), expected=expected, best=best, pairs=int(f['Pairs']),
                              skipped=int(f['Skipped']), start=begin, end=t, elapsed_ms=(t - begin) * 1000 / hz,
                              mismatch=best != expected if proven and expected != 0xffffffff else None))
        sequence.append(decisions[-1])
    # A decoder may be selected well before a real consumer can use it. Do
    # not associate by time proximity, by title or by texture format alone.
    for identity, event in consumers:
        f, at = event['fields'], event['qpc']
        name = f['Consumer']
        if name not in ('nr', 'sr', 'fg') or f['Motion'] != 'discovered' or not start <= at < end:
            continue
        by_key = readings.get((identity[0], fg_timing.etw_int(f.get('DecodeStartQpc'))))
        if not by_key or len(by_key) != 1:
            continue
        steps = next(iter(by_key.values()))
        step = next((d for d in reversed(steps) if d['end'] <= at), None)
        if not step or step['event'] == 'lost':
            continue
        first = step.setdefault('first_use', {})
        if name not in first:
            first[name] = dict(sequence=int(f['Sequence']), qpc=at, depth=f['Depth'],
                               from_start_ms=(at - step['start']) * 1000 / hz,
                               from_decision_ms=(at - step['end']) * 1000 / hz)
    errors = {}
    for hint in sorted({d['hint'] for d in decisions}):
        group = [d for d in decisions if d['hint'] == hint]
        scored = [d['mismatch'] for d in group if d['mismatch'] is not None]
        errors[hint] = dict(verified=len(scored), mismatches=sum(scored),
                            mismatch_rate=sum(scored) / len(scored) if scored else None,
                            direct_losses=sum(d['event'] == 'lost' and d['previous'] == 'direct' for d in group))
    return dict(counts=dict(counts), outcomes=decisions, predictions=errors, initial_config=seed)


def cameras(events, start, end):
    # A camera event reports the preceding observer window, not a point sample.
    prior, totals = {}, defaultdict(Counter)
    for event in events:
        if event['task'] != 'SceneCameraOwners11':
            continue
        fields, t = event['fields'], event['qpc']
        key = (event['pid'], fields['Observer'])
        left = prior.get(key, 0)
        prior[key] = t
        if start <= left < t < end:
            counts = totals[key]
            counts.update({k: int(fields[k]) for k in ('WindowFrames', 'GpuCopies', 'GpuBytes',
                                                       'MappedResources', 'Skipped', 'Recoveries')})
            counts.update(windows=1, alone=int(fields['Alone'] in ('true', '1')))
    return [dict(c, pid=pid, observer=observer, copies_per_frame=c['GpuCopies'] / c['WindowFrames'],
                 bytes_per_frame=c['GpuBytes'] / c['WindowFrames'])
            for (pid, observer), c in totals.items() if c['WindowFrames']]


def consumer_rows(events):
    # A second report for the same consumer and source is not another frame.
    # Conflicting payloads cannot determine which rule was actually consumed.
    seen = {}
    for event in events:
        if event['task'] != 'SceneConsumer':
            continue
        f = event['fields']
        key = (event['pid'], *(f[k] for k in ('Output', 'OutputDevice', 'OutputView', 'OutputGeneration',
                                             'Epoch', 'Sequence', 'Consumer')))
        if key not in seen:
            seen[key] = event
        elif seen[key] and seen[key]['fields'] != f:
            seen[key] = None
    return [(key, event) for key, event in seen.items() if event]


def delivered_rules(f):
    """A method requires a receipt on the actual consumer, never a nearby lookup."""
    for prefix, key in (('Motion', 'Motion'), ('Decode', 'Motion'), ('Depth', 'Depth')):
        layout = fg_timing.etw_int(f.get(prefix + 'Layout'))
        method, field = f.get(prefix + 'Method'), f.get(prefix + 'Field')
        origin, direct = f.get(prefix + 'Source'), f.get(prefix + 'Direct')
        # A dispatched UE4 reconstruction can sample a sparse object SRV.
        # Its binding says nothing about pixel coverage or pure game motion.
        sparse = (prefix == 'Motion' and f.get('Motion') == 'reconstructed'
                  and f.get('ObjectInput') in ('true', '1'))
        if ((not sparse and f.get(key) != 'discovered') or field != key.lower() or not method or not layout
                or not origin or direct not in ('true', 'false', '1', '0')):
            continue
        yield ('object_input' if sparse else prefix.lower(), field, method, f'{layout:016x}',
               fg_timing.etw_int(f.get(prefix + 'Format')),
               origin, direct in ('true', '1'))


def consumption(rows, measure):
    counts, groups = Counter(), defaultdict(list)
    for identity, event in rows:
        f = event['fields']
        name = f['Consumer']
        counts['/'.join((name, f['Motion'], f['Depth']))] += 1
        if name not in ('nr', 'sr', 'fg'):
            continue
        extent = tuple(fg_timing.etw_int(f.get(k)) for k in ('RenderWidth', 'RenderHeight', 'OutputWidth', 'OutputHeight'))
        rules = tuple(delivered_rules(f))
        groups[name, f['Motion'], f['Depth'], extent, rules].append((identity[:-2], int(f['Sequence']), event['qpc']))
    streams = []
    for (name, motion, depth, extent, rules), observations in groups.items():
        runs, last = [], None
        for stream, seq, t in observations:
            if last != (stream, seq):
                runs.append([])
            runs[-1].append(t)
            last = stream, seq + 1
        fields = [dict(binding=binding, field=field, method=method, layout=layout,
                       format=fmt, source=source, direct=direct)
                  for binding, field, method, layout, fmt, source, direct in rules]
        streams.append(dict(consumer=name, motion=motion, depth=depth, render=list(extent[:2]),
                            output=list(extent[2:]), rules=fields or None, frames=len(observations),
                            first_qpc=runs[0][0], last_qpc=runs[-1][-1], receipt_cadence=measure(runs)))
    return dict(counts) or None, streams or None


def source(frames, start, end, hz, measure):
    runs, cpu, owner, gpu = [], [], [], []
    previous = None
    for frame in frames:
        a = frame['begin']
        if not start <= a < end or frame.get('presented', a) >= end:
            continue
        if (previous is None or frame['stream'] != previous['stream']
                or frame['sequence'] <= previous['sequence']
                or 'presented' not in frame and frame['sequence'] != previous['sequence'] + 1):
            runs.append([])
        runs[-1].append(a)
        previous = frame
        if a <= frame['end'] < end:
            cpu.append((frame['end'] - a) * 1000 / hz)
        if a <= frame.get('enter', 0) <= frame.get('leave', 0) <= frame['end'] < end:
            owner.append((frame['leave'] - frame['enter']) * 1000 / hz)
        if frame.get('gpu_copy_us') is not None and isfinite(frame['gpu_copy_us']) and frame['gpu_copy_us'] >= 0:
            gpu.append(frame['gpu_copy_us'] / 1000)
    return dict(frames=sum(map(len, runs)), cadence=measure(runs), cpu_elapsed=distribution(cpu),
                owner_elapsed=distribution(owner), gpu_copy=distribution(gpu))


def snapshot_cost(rows, hz):
    """DEV stages are cumulative CPU counters. Overlapping timers are not additive."""
    if not rows:
        return None
    scenes = [r['scene'] for r in rows]
    dx = [s.get('dx11', {}) for s in scenes]
    audits = [d.get('audit', {}) for d in dx]
    databases = [s['database'] for s in scenes if s.get('database')]
    result = dict(reads=len(rows), begin_qpc=rows[0]['qpc'], end_qpc=rows[-1]['qpc'],
                  scope=rows[0].get('scope', 'inside_window'),
                  database_observed=dict(first=databases[0], last=databases[-1]) if databases else None,
                  audit_states=dict(Counter(a['state'] for a in audits if 'state' in a)) or None,
                  cpu_us=None, constants=None, audit_delta=None)
    if len(rows) < 2 or result['begin_qpc'] >= result['end_qpc']:
        return result

    def delta(items, key):
        values = [x.get(key) for x in items]
        if (not all(type(v) is int and v >= 0 for v in values)
                or any(a > b for a, b in zip(values, values[1:]))):
            return None
        return values[-1] - values[0]

    counters = [d.get('constants', {}).get('cpu', {}) for d in dx]
    if any(c and c.get('qpc_frequency') != hz for c in counters):
        raise ValueError('Constant CPU timer frequency differs from the trace')
    if all(counters):
        stages = {}
        for key in sorted({'unmap'} | {k for c in counters for k, v in c.items() if isinstance(v, dict)}):
            values = [c.get(key, {}) for c in counters]
            calls, samples, ticks = (delta(values, k) for k in ('calls', 'samples', 'qpc'))
            stages[key] = None
            if None in (calls, samples, ticks):
                continue
            # A lifetime high-water mark can confirm a new peak, never a
            # smaller peak in this interval. Only sampled calls own ticks.
            peak = delta(values, 'max_qpc')
            stages[key] = dict(calls=calls, samples=samples, sampled_us=ticks * 1e6 / hz if samples else None,
                               mean_sample_us=ticks * 1e6 / hz / samples if samples else None,
                               new_peak_us=values[-1]['max_qpc'] * 1e6 / hz if peak and samples else None)
        result['constants'] = dict(windows=delta(counters, 'windows'), stages=stages)
    if len({s.get('discovery_generation') for s in scenes}) != 1:
        return dict(result, reason='discovery_generation_changed')
    cpu = [d.get('cpu_us', {}) for d in dx]
    result['taa_delta'] = {k: delta(dx, k) for k in ('matches', 'decoded', 'attempts', 'commits', 'failed')}
    durations = {k: delta(cpu, k) for k in ('decode', 'gate', 'evaluate', 'write')}
    if any(cpu) and (any(result['taa_delta'].values()) or any(durations.values())):
        result['cpu_us'] = durations
    if any(audits):
        result['audit_delta'] = {k: delta(audits, k) for k in
                                 ('observations', 'depth_frames', 'motion_checks', 'motion_receipts',
                                  'motion_deliveries', 'motion_losses', 'watch_windows')}
    return result


def window_cost(data, window, hz):
    a, b = window['start'], window['end']
    inside = [r for r in data.get('snapshots', []) if a <= r['qpc'] <= r['finish'] < b]
    if len(inside) < 2:
        for sample in data.get('samples', []):
            if sample['name'] != window['name']:
                continue
            # --measure snapshots bracket the interval, including preparation
            # and screenshots. Do not divide those counters by in-window frames.
            edges = [dict(qpc=sample[side + '_evidence']['read_qpc'], scene=sample[side], scope='bracketing_reads')
                     for side in ('before', 'after') if sample.get(side) and 'read_qpc' in sample.get(side + '_evidence', {})]
            if len(edges) == 2 and edges[0]['qpc'] <= a < b <= edges[-1]['qpc']:
                return snapshot_cost(edges, hz)
    return snapshot_cost(inside, hz)


def stopped(receipt, etl):
    if (not receipt['stopped'] or not 0 < receipt['start_qpc'] < receipt['end_qpc']
            or receipt['qpc_frequency'] <= 0 or (etl and runner.sha(etl) != receipt['etl_sha256'].lower())):
        raise ValueError('Unverified ETL receipt')


def trace_rows(receipt, pid, xml, etl, reader, scratch):
    if not xml.is_file():
        if not etl:
            raise ValueError('Missing trace XML and ETL')
        xml = scratch / f'{pid}.xml'
        export([str(reader.resolve(strict=True)), str(etl.resolve(strict=True)), str(pid), str(xml)], scratch)
    trace = fg_timing.read_vfg_trace(xml, pid, include_scene=True)
    if (not trace['valid'] or trace['session'] != receipt['session']
            or trace['qpc_frequency'] != receipt['qpc_frequency']):
        raise ValueError('ETL loss, invalid clock or session mismatch')
    return trace


def export(command, scratch, stdout=None):
    scratch = str(scratch)
    subprocess.run(command, cwd=scratch, stdin=subprocess.DEVNULL, stdout=stdout, timeout=120, check=True,
                   env=dict(os.environ, TEMP=scratch, TMP=scratch, TMPDIR=scratch),
                   creationflags=subprocess.CREATE_NO_WINDOW)


def packets(path, pid, hz):
    wire = bridge_metrics.read_wire(path)
    if wire['reason'] or wire['pid'] != pid or wire['hz'] != hz:
        raise ValueError('PresentMon status, PID or clock mismatch')
    return wire['packets']


def application(trace, hwnd):
    for row in trace['application']:
        f = row['fields']
        if f.get('Window') and int(f['Window']) != hwnd:
            continue
        seq = int(f['SourceSequence'])
        if not seq or fg_timing.etw_int(f['Result']) != 0:
            continue
        yield dict(begin=int(f['EntryQpc']), end=int(f['ReturnQpc']), sequence=seq,
                   stream=(row['task'], f['Frontend'], f['Generation'], f['SourceEpoch']),
                   enter=int(f['OwnerEnterQpc']), leave=int(f['OwnerReturnQpc']))


def bridge(run, observe, reader, scratch):
    guard = read(run / 'bridge-analysis.json')
    if not all(guard.get(k) is True for k in ('passed', 'guard_verified', 'capture_verified')):
        raise ValueError('Incomplete protected Carrier capture')
    folder = run / guard['trial'] / 'carrier-capture'
    capture = read(folder / 'capture.json')
    session = capture['session']
    pid, output, hz = session['source_pid'], session['processor_pid'], session['frequency']
    if (not capture['ok'] or capture['source']['pid'] != pid or capture['output']['pid'] != output
            or session['output_window'] != capture['output']['hwnd']):
        raise ValueError('Carrier session identity mismatch')
    frames = []
    with (run / 'NR-Nexus-Carrier/NR-Nexus-Bridge.jsonl').open(encoding='utf-8-sig') as lines:
        for line in lines:
            row = json.loads(line)
            if (row['type'] == 'frame' and not row['redraw'] and not row['editing'] and row['visible']
                    and row['present_result'] == 0 and row['display_epoch'] == capture['display_epoch']
                    and capture['start_qpc'] <= row['source_qpc'] and row['presented_qpc'] < capture['end_qpc']
                    and all(row[k] == session[k] for k in ('session_qpc', 'source_pid', 'processor_pid', 'generation'))):
                frames.append(dict(begin=row['source_qpc'], end=row['source_submitted_qpc'], stream=row['display_epoch'],
                                   presented=row['presented_qpc'], submitted=row['submitted_qpc'],
                                   sequence=row['sequence'], gpu_copy_us=row.get('gpu_copy_us')))
    npm = folder / 'presentmon.npm1'
    if (len(frames) != capture['source_frames'] or not frames or frames[0]['sequence'] != capture['first_sequence']
            or frames[-1]['sequence'] != capture['last_sequence'] or runner.sha(npm) != capture['presentmon']['sha256']):
        raise ValueError('Carrier inputs differ from the protected interval')
    metrics = read(run / 'bridge-metrics.json')
    metric, = [m for m in metrics['sessions'] if m['session'] == session]
    if (not metric['diagnostics_complete'] or metric['active_frames'] != len(frames)
            or any(metrics[k] != capture[k] for k in ('start_qpc', 'end_qpc'))):
        raise ValueError('Incomplete or mismatched Carrier diagnostics')
    events, identity = [], dict(pid=pid, output_pid=output, qpc_frequency=hz, session_qpc=session['session_qpc'])
    if not observe and (folder / 'work/vfg-display.etl').is_file():
        observe = folder / 'work'
    # An optional source observer starts before the game. Its recorder PID is not the game PID.
    if observe:
        receipt = read(observe / 'vfg-capture-receipt.json')
        etl = observe / 'vfg-display.etl'
        stopped(receipt, etl)
        if (hz != receipt['qpc_frequency'] or not receipt['start_qpc'] <= capture['start_qpc']
                < capture['end_qpc'] <= receipt['end_qpc']):
            raise ValueError('Observation does not cover the Carrier window')
        identity.update(session=receipt['session'], etl_sha256=receipt['etl_sha256'])
        for target in (pid, output):
            trace = trace_rows(receipt, target, observe / f'{target}.xml', etl, reader, scratch)
            events.extend(trace['scene_events'])
    return dict(identity=identity, start=capture['start_qpc'], end=capture['end_qpc'], events=events, frames=frames,
                source_basis='bridge_retained_source_qpc', hwnd=session['output_window'], packets=packets(npm, output, hz),
                bridge={k: metric[k] for k in ('source_callback_fps', 'skipped_source_sequences', 'retained_sources')})


def json_rows(path):
    with path.open(encoding='utf-8-sig') as stream:
        return [json.loads(line) for line in stream if line.strip()]


def forest_windows(inputs, snapshots, hz):
    """Reproduce the reviewed cabin and exterior stages from recorded camera inputs."""
    turns = [row for row in inputs if row.get('camera_dx')]
    if not turns or turns[0].get('scene') != 'cabin.png':
        return []
    outside = next((i for i, row in enumerate(turns) if row.get('scene') == 'outside.png'), None)
    if (not outside or any(row.get('scene') != ('cabin.png' if i < outside else 'outside.png')
                           for i, row in enumerate(turns))):
        return []
    # Manual actions used wall time. Project them back onto this recording's
    # QPC clock, never onto a different run or a screenshot timestamp.
    offsets = [r['time'] - r['qpc'] / hz for r in snapshots if 'time' in r]
    if not offsets:
        return []
    delta = median(offsets)
    ticks = [round((r['time'] - delta) * hz) for r in turns]
    if any(a >= b for a, b in zip(ticks, ticks[1:])):
        raise ValueError('Unordered camera movement')
    return [dict(name=name, kind=kind, scene=scene, basis='manual_camera_input',
                 clock_spread_ms=(max(offsets) - min(offsets)) * 1000, start=round(a), end=round(b))
            for name, kind, scene, a, b in (
                ('before_walk', 'sample', 'cabin', ticks[0] - 5 * hz, ticks[0] - .8 * hz),
                ('cabin_walk', 'turn', 'cabin', ticks[0], ticks[0] + 3 * hz),
                ('sweep', 'turn', 'outside', ticks[outside], ticks[-1] + .15 * hz),
                ('stable', 'stable', 'outside', ticks[-1] + 2 * hz, ticks[-1] + 12 * hz))]


def dev_profile(run, base, receipt, data):
    """Use the existing DEV recording, with the same process and trace lifetime."""
    target = read(base / 'target.json') if (base / 'target.json').is_file() else {}
    context = data.setdefault('context', {})
    context.update(game=target.get('game'), build=target.get('steam_build_id'),
                   script=target.get('capture_script_sha256'))
    if (base / 'loaded-module.json').is_file():
        loaded = read(base / 'loaded-module.json')
        if loaded.get('pid') != receipt['pid']:
            raise ValueError('Module observation belongs to a different process')
        context['addon'] = loaded.get('sha256')
    if not (run / 'scene.jsonl').is_file():
        return
    rows = json_rows(run / 'scene.jsonl')
    if (run / 'runtime.json').is_file():
        runtime = read(run / 'runtime.json')
        if (any(runtime['window'][k] != receipt[k] for k in ('pid', 'created', 'hwnd'))
                or runtime.get('samples', len(rows)) != len(rows) or runtime.get('completed') is False):
            raise ValueError('Incomplete or mismatched DEV profile')
    elif not all(r.get('pid') and r.get('created') for r in rows):
        raise ValueError('DEV profile lacks process identity')
    before = receipt['start_qpc']
    for row in rows:
        if (any(row.get(k, receipt[k]) != receipt[k] for k in ('pid', 'created'))
                or not before <= row['qpc'] <= row['finish'] <= receipt['end_qpc']):
            raise ValueError('DEV sample outside this process or capture')
        before = row['finish']
    data['snapshots'] = [r for r in rows if r.get('scene')]
    if (run / 'inputs.json').is_file():
        inputs = read(run / 'inputs.json')
        expected = inputs.get('sha256', {}).get('renodx-dlss5.addon64')
        if expected and context.get('addon') and expected.lower() != context['addon'].lower():
            raise ValueError('Loaded module differs from profile')
        context['settings'] = {k: v for k, v in (inputs.get('settings') or {}).items() if type(v) in (int, float, bool)}
    if (run / 'start.ini').is_file():
        config = configparser.ConfigParser(interpolation=None, strict=False)
        with (run / 'start.ini').open(encoding='utf-8-sig') as stream:
            config.read_file(stream)
        data['seed'] = bool(config.get('SceneFeed', 'LearnedMotion', fallback='').strip())
    if context['game'] == 'the-forest' and (run / 'manual-inputs.jsonl').is_file():
        inputs = json_rows(run / 'manual-inputs.jsonl')
        if any(r[k] != receipt[k] for r in inputs for k in ('pid', 'created')):
            raise ValueError('Camera input belongs to a different process')
        stages = forest_windows(inputs, rows, receipt['qpc_frequency'])
        data['stages'] = [w for w in stages if data['start'] <= w['start'] < w['end'] <= data['end']]


def native(run, args, scratch, perf):
    base = run / 'run' if (run / 'run/vfg-capture-receipt.json').is_file() else run
    receipt = base / 'vfg-capture-receipt.json'
    archive = not receipt.is_file()
    receipt = read(run / 'summary.json')['receipt'] if archive else read(receipt)
    etl = args.etl or next((p for p in (base / 'vfg-display.etl', base / 'capture-review/vfg-display.etl')
                            if p.is_file()), None)
    stopped(receipt, etl)
    pid, hz, hwnd = receipt['pid'], receipt['qpc_frequency'], receipt['hwnd']
    if not archive:
        guard, owner = read(base / 'guard-complete.json'), read(base / 'owned-process.json')
        if (not all(guard[k] for k in ('verified', 'owned_process_exited', 'collectors_stopped'))
                or any(receipt[k] != owner[k] for k in ('pid', 'created', 'hwnd', 'path'))):
            raise ValueError('Capture owner or recovery mismatch')
    if perf and (perf['trace']['sha256'] != receipt['etl_sha256'] or perf['trace']['session'] != receipt['session']
                 or perf['trace']['pid'] != pid or perf['trace']['qpc_frequency'] != hz):
        raise ValueError('Performance report belongs to another trace')
    trace = trace_rows(receipt, pid, run / 'trace.xml', etl, args.reader, scratch)
    npm = args.npm1 or next((p for p in (run / 'display.npm1', run / 'learn-display.npm1') if p.is_file()), None)
    if npm and npm.name == 'learn-display.npm1' and npm.with_name('learn-display-receipt.json').is_file():
        saved = read(npm.with_name('learn-display-receipt.json'))
        if saved['pid'] != pid or saved['created'] != receipt['created'] or saved['returncode'] != 0:
            raise ValueError('PresentMon lifetime mismatch')
    if not npm:
        if not etl:
            raise ValueError('Missing PresentMon recording')
        npm = scratch / 'display.npm1'
        with npm.open('xb') as stream:
            export([str(args.monitor.resolve(strict=True)), '--etl', str(etl.resolve(strict=True)), '--pid', str(pid)],
                   scratch, stream)
    data = dict(identity={k: receipt[k] for k in ('pid', 'created', 'qpc_frequency', 'session', 'etl_sha256')},
                start=receipt['start_qpc'], end=receipt['end_qpc'], hwnd=hwnd, packets=packets(npm, pid, hz),
                events=trace['scene_events'], frames=sorted(application(trace, hwnd), key=itemgetter('begin')),
                source_basis='application_entry_qpc')
    if data['frames']:
        data['application_tasks'] = dict(Counter(f['stream'][0] for f in data['frames']))
        if set(data['application_tasks']) == {'Dx11OrdinaryApplicationPresent'}:
            data['source_basis'] = 'dx11_reshade_present_callback_qpc'
    if (base / 'scene-feed.json').is_file():
        meta = read(base / 'scene-feed.json')
        if meta['plan']['options'].get('measure'):
            performance.verified_capture(base, 'measure')
            data['samples'] = meta['samples']
    if not archive:
        dev_profile(run, base, receipt, data)
    return data


def archived(perf, meta=None):
    # Only the original period's display receipts survive normal cleanup. No
    # raw CPU calls or display intervals across sample boundaries can be rebuilt.
    trace = perf['trace']
    if not trace['valid'] or perf.get('schema') != 'scene-feed-performance/1':
        raise ValueError('Invalid archived measurement')
    data = dict(identity={k: trace[k] for k in ('pid', 'qpc_frequency', 'session', 'sha256')},
                frames=[], events=[], source_basis=None, hwnd=trace['hwnd'], packets=[], partial=True)
    if meta:
        boundary = itemgetter('name', 'start', 'end')
        if (not meta['complete'] or any(meta['trace'][k] != trace[k] for k in ('session', 'sha256'))
                or any(meta['identity'][k] != trace[k] for k in ('pid', 'hwnd'))
                or meta['identity']['created'] != trace['process_created_filetime']
                or meta['qpc_frequency'] != trace['qpc_frequency']
                or any(meta[k] != perf[k] for k in ('plan', 'script_sha256'))
                or list(map(boundary, meta['samples'])) != list(map(boundary, perf['periods']))):
            raise ValueError('Archived DEV samples do not match the performance report')
        data['samples'] = meta['samples']
    for period in perf['periods']:
        if period['display_status'] != 'observed' or period.get('present_outcomes', {}).get('U'):
            continue
        for p, stamp, basis, role, present, os_stamp, token, phase, count in period['display_stamps']:
            d = bridge_metrics.Receipt(stamp, os_stamp, basis == 'H', role, (-1, -1), token, phase, count, present)
            data['packets'].append(bridge_metrics.Packet(period['chain'], p, 'S', trace['hwnd'], [d]))
    return data


def event_key(event):
    f, name = event['fields'], event['task']
    if name == 'SceneMotionReading':
        return int(f['ObservedQpc']), name + '/' + f['Event'] + '/' + f['Hint']
    if name == 'SceneConsumer':
        name += '/' + f['Consumer'] + '/' + f['Motion'] + '/' + f['Depth']
    return event['qpc'], name


def windows(data, extra, focus_ms):
    ident = data['identity']
    hz = ident['qpc_frequency']
    partial = data.get('partial')
    spans = []
    if not partial:
        spans.append(dict(name='capture', kind='capture', start=data['start'], end=data['end']))
    for sample in data.get('samples', []):
        if sample.get('complete') is False:
            raise ValueError('Incomplete performance sample')
        name = sample['name']
        kind = 'turn' if 'turn' in name or 'pan-' in name else 'static' if 'static' in name else 'sample'
        spans.append(dict(name=name, kind=kind, start=sample['start'], end=sample['end']))
    if extra:
        if partial or any(extra.get(k) != ident[k] for k in ('pid', 'qpc_frequency', 'session', 'session_qpc') if k in ident):
            raise ValueError('Stage windows do not match this recording')
        spans.extend(extra['windows'])
    used = {w['name'] for w in spans}
    spans.extend(w for w in data.get('stages', []) if w['name'] not in used)
    if not partial:
        # First *observed* consumption may be much later than activation. A
        # discovery receipt cannot attribute the effect to any particular rule.
        readers = [r for _, r in data['consumer_rows'] if data['start'] <= r['qpc'] < data['end']
                   and r['fields']['Consumer'] in ('nr', 'sr', 'fg')]
        actual = [r['qpc'] for r in readers if r['fields']['Motion'] in ('discovered', 'reconstructed')
                  or r['fields']['Depth'] == 'discovered']
        targeted = [r['qpc'] for r in readers if any(rule[-1] for rule in delivered_rules(r['fields']))]
        direct = [d['end'] for d in data['learning']['outcomes'] if d['event'] == 'direct']
        for label, anchors in (('first_observed', actual), ('first_direct', direct), ('first_targeted', targeted)):
            if not anchors:
                continue
            t = min(anchors)
            span = max(1, round(focus_ms * hz / 1000))
            spans.append(dict(name=label, kind=label, anchor=t,
                              start=max(data['start'], t - span), end=min(data['end'], t + span)))
        for index, d in enumerate(data['learning']['outcomes']):
            if d['previous'] == 'start' and data['start'] <= d['start'] < d['end'] < data['end']:
                spans.append(dict(name=f"learning-{index+1}", kind='learning', start=d['start'],
                                  end=d['end'] + 1, hint=d['hint'], layout=d['layout'], verdict=d['event'],
                                  format=d['format'], turned=d['turned'], phase=d['phase'], best=d['best']))
    if len({w['name'] for w in spans}) != len(spans):
        raise ValueError('Duplicate window name')
    for w in spans:
        if (not w['name'] or not w['kind'] or not all(type(w[k]) is int for k in ('start', 'end'))
                or not 0 < w['start'] < w['end']
                or not partial and not data['start'] <= w['start'] < w['end'] <= data['end']):
            raise ValueError('Missing or out-of-bounds stage')
    return spans


def analyze(data, threshold=33.333, focus_ms=500, extra=None, perf=None):
    if not all(isfinite(v) and v > 0 for v in (threshold, focus_ms)):
        raise ValueError('Expected positive finite durations')
    hz, hwnd = data['identity']['qpc_frequency'], data['hwnd']
    events = sorted(data['events'], key=itemgetter('qpc'))
    timeline = sorted(map(event_key, events))
    measured = {p['name']: p for p in perf['periods']} if perf else {}
    if perf and not data.get('samples'):
        data['samples'] = list(measured.values())
    data['consumer_rows'] = consumer_rows(events)
    data['learning'] = None if data.get('partial') else motion(
        events, data['start'], data['end'], hz, data.get('seed'), data['consumer_rows'])
    spans = windows(data, extra, focus_ms)
    markers = [w for w in spans if w['kind'] != 'capture']
    # A foreground screenshot can overlap several gaps outside the active
    # measurement. Annotate those intervals without dropping or splitting them.
    for sample in data.get('samples', []):
        for side in ('before', 'after'):
            evidence = sample.get(side + '_evidence') or {}
            first, last = evidence.get('screenshot_begin'), evidence.get('screenshot_end')
            if first and last and first < last:
                markers.append(dict(name=f"{sample['name']}-{side}-screenshot", kind='screenshot',
                                    start=first, end=last))

    def measure(runs):
        return cadence(runs, hz, threshold, timeline, markers)

    periods = {}
    for w in spans:
        a, b = w['start'], w['end']
        lo, hi = a, b
        if data.get('bridge'):
            retained = [f for f in data['frames'] if a <= f['begin'] and f['presented'] < b]
            lo, hi = (retained[0]['submitted'], retained[-1]['presented'] + 1) if retained else (0, 0)
        rows = [p for p in data['packets'] if lo <= p.start < hi]
        chains = {p.chain for p in rows if p.hwnd == hwnd and p.chain and p.outcome == 'S' and p.displays}
        same = [p for p in rows if p.chain in chains]
        if not data.get('partial') and any(p.start >= q.start for p, q in zip(same, same[1:])):
            display = dict(reason='nonmonotonic_present')
        elif len(chains) == 1 and all(p.hwnd == hwnd for p in same):
            display = hardware(same, hi, hz, measure)
        else:
            display = dict(reason='ambiguous_chain_or_hwnd' if chains else 'missing_display')
        if data.get('partial'):
            display.pop('output_present', None)
            display.pop('outcomes', None)
        src = source(data['frames'], a, b, hz, measure) if data['frames'] else None
        whole = display.get('hardware_content') if display.get('complete') else None
        metrics = {}
        base = (src or {}).get('cadence')
        for prefix, stats in (('', whole), ('base_', base),
                              ('hardware_base_', display.get('hardware_base') if display.get('complete') else None)):
            for key in ('p99_ms', 'p999_ms', 'stutters', 'stutter_ms', 'excess_ms'):
                metrics[prefix + key] = (stats or {}).get(key)
        metrics.update(base_fps=(base or {}).get('fps'), display_fps=(whole or {}).get('fps'))
        counts, streams = consumption((r for r in data['consumer_rows'] if a <= r[1]['qpc'] < b), measure)
        segment = dict(window=w, seconds=(b - a) / hz, metrics=metrics, source=src, display=display,
                       cameras=cameras(events, a, b) or None,
                       consumers=counts, consumer_streams=streams, dev=window_cost(data, w, hz))
        p = measured.get(w['name'])
        if p:
            if (p['start'], p['end']) != (a, b):
                raise ValueError('Original performance window changed')
            # Preserve the original period and clock choice, including any failed checks.
            segment['performance'] = {k: p.get(k) for k in ('clock_check', 'content_cadence', 'base_cadence',
                                                           'cpu_percent_one_logical', 'board', 'gpu_busy_ms')}
            metrics['power_w'] = ((p.get('board') or {}).get('power_w') or {}).get('mean')
        periods[w['name']] = segment
    missing = sorted({'capture', 'first_observed', 'first_direct', 'first_targeted', 'learning',
                      'stable', 'turn', 'load', 'transition', 'shader_compile'}
                     - {w['kind'] for w in spans})
    return dict(schema='scene-feed-cost/1', identity=data['identity'], bridge=data.get('bridge'),
                context=data.get('context'), application_tasks=data.get('application_tasks'),
                source_basis=data['source_basis'] if data['frames'] else None,
                threshold_ms=threshold, first_radius_ms=focus_ms, missing_windows=missing,
                learning=data['learning'], periods=periods)


def reduce(run, args, scratch):
    perf_path = run / 'scene-feed-performance.json'
    perf = read(perf_path) if perf_path.is_file() else None
    if (run / 'bridge-analysis.json').is_file():
        data = bridge(run, args.observe, args.reader, scratch)
    elif perf and not (args.etl or args.npm1 or (run / 'capture-review/vfg-display.etl').is_file()
                       or (run / 'trace.xml').is_file() and any((run / p).is_file()
                                                                for p in ('display.npm1', 'learn-display.npm1'))):
        path = run / 'scene-feed.json'
        data = archived(perf, read(path) if path.is_file() else None)
    else:
        data = native(run, args, scratch, perf)
    if perf:
        base = perf.get('baseline', {})
        context = data.setdefault('context', {})
        for key in ('game', 'scene', 'build', 'addon'):
            if key in base:
                context[key] = base[key]
    result = analyze(data, args.stutter_ms, args.focus_ms, read(args.windows) if args.windows else None, perf)
    return result, perf


def matching_scope(left, right, x, y):
    """Source labels can agree while the underlying selected bindings differ."""
    checks = {}
    contexts = [r.get('context') or {} for r in (left, right)]
    for key in ('game', 'build', 'scene'):
        values = [(p['window'].get(key) if key == 'scene' else None) or c.get(key)
                  for p, c in zip((x, y), contexts)]
        checks[key] = values[0] == values[1] if all(values) else None
    signatures, dimensions, bindings = [], [], []
    for p in (x, y):
        streams = p.get('consumer_streams') or []
        signatures.append({(s['consumer'], s['motion'], s['depth']) for s in streams})
        dimensions.append({(s['consumer'], *s['render'], *s['output']) for s in streams})
        bindings.append({(s['consumer'], s['motion'], s['depth'], *s['render'], *s['output'],
                          tuple((f['binding'], f['field'], f['method'], f['layout'], f['format'])
                                for f in s['rules'] or [])) for s in streams})
    checks['consumer_inputs'] = signatures[0] == signatures[1] if all(signatures) else None
    checks['active_dimensions'] = (dimensions[0] == dimensions[1] if all(dimensions)
                                   and all(all(row[1:]) for group in dimensions for row in group) else None)
    checks['delivered_fields'] = (bindings[0] == bindings[1] if all(bindings)
                                  and all(row[-1] for group in bindings for row in group) else None)
    checks['matched_scope'] = all(checks.values())
    return checks


def reading_arms(first, second):
    """Compare identified decoders; their observation is not a consumer receipt."""
    for key in ('game', 'build'):
        values = [(report.get('context') or {}).get(key) for report in (first, second)]
        if all(values) and values[0] != values[1]:
            return []
    arms = []
    for report in (first, second):
        rows = defaultdict(list)
        for d in (report.get('learning') or {}).get('outcomes', []):
            if not d['independently_proven'] and d['event'] != 'direct':
                continue
            index = d['best'] if d['independently_proven'] else d['expected']
            if index != 0xffffffff:
                rows[d['layout'], d['format'], d['turned'], index].append(d)
        arms.append(rows)
    result = []
    for key in sorted(arms[0].keys() & arms[1].keys()):
        if any(len(arm[key]) != 1 for arm in arms):
            continue
        group = [arm[key][0] for arm in arms]
        result.append(dict(layout=key[0], format=key[1], turned=key[2], reading=key[3],
                           observations=[{k: d[k] for k in ('event', 'hint', 'phase', 'pairs', 'skipped', 'elapsed_ms')}
                                         for d in group]))
    return result


def compare(left, right, varied):
    a, first = left
    b, second = right
    match = (performance.compare(first, second, varied) if first and second else
             dict(matched_recorded_conditions=False, unknown=['no_matched_performance_baselines']))
    deltas, matched, scopes = {}, {}, {}
    def signature(w):
        if w['kind'] == 'learning':
            return tuple(w.get(k) for k in ('layout', 'format', 'turned', 'verdict', 'best'))
        return w['kind'], w['name']

    groups = []
    for report in (a, b):
        group = defaultdict(list)
        for name, period in report['periods'].items():
            group[signature(period['window'])].append(name)
        groups.append(group)
    for key, x in a['periods'].items():
        sig = signature(x['window'])
        if len(groups[0][sig]) != 1 or len(groups[1][sig]) != 1:
            continue
        matched[key] = groups[1][sig][0]
        y = b['periods'][matched[key]]
        scope = scopes[key] = matching_scope(a, b, x, y)
        if any(value is False for name, value in scope.items() if name != 'matched_scope'):
            continue
        deltas[key] = {k: y['metrics'][k] - v for k, v in x['metrics'].items()
                       if v is not None and y['metrics'].get(k) is not None}
    return dict(conditions=match, corresponding_windows=matched, scope_checks=scopes,
                matching_readings=reading_arms(a, b), second_minus_first=deltas)


def luma_reference(path):
    """Read this project's DX11 fixture, keeping the shared and distinct work separate."""
    lines = path.read_text(encoding='utf-8-sig').strip().splitlines()
    verdict = re.fullmatch(r'PASS (WARP|NATIVE_GPU) DX11 capture cost, native 4K layout', lines[-1] if lines else '')
    if not verdict or not lines[0].startswith('GPU fixture: '):
        raise ValueError('Expected a completed DX11 capture cost fixture')
    native = verdict[1] == 'NATIVE_GPU'
    if ('software=0' if native else 'software=1') not in lines[0].split():
        raise ValueError('DX11 reference adapter type mismatch')
    layout = dict(item.split('=', 1) for item in lines[1].split())
    if (layout.get('layout') != 'Stray_DX11_0x3DE48FAE' or layout.get('size') != '3840x2160'
            or layout.get('shader') != 'fixture' or (layout.get('b0'), layout.get('b1')) != ('4096', '8192')
            or layout.get('input') not in ('synthetic', 'capture_with_synthetic_border')):
        raise ValueError('Unsupported resource reference layout')
    stats, crop = {}, None
    for line in lines[2:-1]:
        name, *fields = line.split()
        args = dict(field.split('=', 1) for field in fields)
        if name == 'crop':
            crop = {k: (float(v) if k == 'max_motion_px' else int(v)) for k, v in args.items()}
            continue
        if name in stats:
            raise ValueError('Repeated reference timing')
        record = {k: int(args[k]) for k in ('samples', 'per_sample')}
        record.update({k: float(args[k]) for k in ('p50_us', 'p95_us')})
        if (min(record['samples'], record['per_sample']) <= 0
                or not 0 <= record['p50_us'] <= record['p95_us'] < float('inf')):
            raise ValueError('Invalid timing samples')
        stats[name] = record
    if (layout['input'] == 'capture_with_synthetic_border') != bool(crop):
        raise ValueError('Missing or unexpected capture crop')
    luma, nexus = (stats.get('cpu.shared.' + key) for key in ('luma_cs_resources', 'nexus_view_reader_subset'))
    if not luma or not nexus or any(luma[k] != nexus[k] for k in ('samples', 'per_sample')):
        raise ValueError('Unpaired resource read samples')
    domain = 'gpu' if native else 'warp'
    guides = stats.get(domain + '.separate.nexus_guides')
    if not guides or ('warp' if native else 'gpu') + '.separate.nexus_guides' in stats:
        raise ValueError('Wrong reference timing domain')
    return dict(level=verdict[1], sha256=runner.sha(path), device=lines[0].removeprefix('GPU fixture: '),
                fixture=layout, crop=crop, shared_cpu=dict(bindings=['t1/color', 't2/depth', 't3/motion', 'u0/output'],
                luma=luma, nexus=nexus, nexus_minus_luma_us={k: nexus[k] - luma[k] for k in ('p50_us', 'p95_us')}),
                separate_cpu={k.removeprefix('cpu.separate.'): v for k, v in stats.items() if k.startswith('cpu.separate.')},
                nexus_gpu=guides if native else None, nexus_warp=None if native else guides, luma_gpu=None)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run', type=Path)
    parser.add_argument('--luma-reference', action='extend', nargs='+', type=Path,
                        help='Existing Stray DX11 resource fixture logs. Can also be reduced separately.')
    parser.add_argument('--reader', type=Path, default=ROOT / '.local/game-test/read-vfg-etl.exe')
    parser.add_argument('--monitor', type=Path, default=ROOT / 'build/dev-control/Release/NR-Nexus/monitor/nexus-presentmon.exe')
    for option in ('windows', 'observe', 'npm1', 'etl', 'compare-with', 'other-windows', 'other-observe', 'output'):
        parser.add_argument('--' + option, type=Path)
    parser.add_argument('--stutter-ms', type=float, default=33.333)
    parser.add_argument('--focus-ms', type=float, default=500)
    parser.add_argument('--vary', action='append', default=[])
    args = parser.parse_args()
    if not args.run and (not args.luma_reference or args.compare_with or args.windows or args.observe or args.etl or args.npm1):
        parser.error('Supply --run for a game capture or --luma-reference for standalone fixture summaries')
    if not args.compare_with and (args.vary or args.other_windows or args.other_observe):
        parser.error('Comparison options require --compare-with')
    result = dict(schema='scene-feed-cost/1')
    if args.run:
        with project_temporary_directory() as folder:
            first = reduce(args.run.resolve(strict=True), args, Path(folder))
            result = first[0]
            if args.compare_with:
                args.observe, args.windows, args.etl, args.npm1 = args.other_observe, args.other_windows, None, None
                scratch = Path(folder) / 'second'
                scratch.mkdir()
                second = reduce(args.compare_with.resolve(strict=True), args, scratch)
                result = dict(first=first[0], second=second[0], comparison=compare(first, second, args.vary))
    if args.luma_reference:
        result['dx11_fixture_references'] = [luma_reference(p) for p in args.luma_reference]
    text = json.dumps(result, indent=2, allow_nan=False)
    if args.output:
        with args.output.open('x', encoding='utf-8') as stream:
            stream.write(text + '\n')
    else:
        print(text)


if __name__ == '__main__':
    main()
