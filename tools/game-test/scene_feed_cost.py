"""Offline pacing, learning and stutter evidence from existing Scene Feed captures."""
import argparse
from bisect import bisect_right
from collections import Counter, defaultdict
import json
from math import ceil, isfinite
from operator import itemgetter
import os
from pathlib import Path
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
    gaps, stalls, markers = [], [], Counter()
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
            tags.update('window/' + w['name'] for w in windows if w['start'] < b and a < w['end'])
            markers.update(tags.keys())
            stalls.append(dict(start=a, end=b, ms=ms, events=dict(tags)))
    if not gaps:
        return None
    total = sum(g['ms'] for g in stalls)
    return dict(**distribution(gaps), fps=bridge_metrics._cadence(runs, hz)['fps'],
                stutters=len(stalls), stutter_ms=total, excess_ms=total - threshold * len(stalls),
                stutters_by_event=dict(markers), intervals=stalls)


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


def motion(events, start, end, hz):
    """A saved reading is a prediction. Only an independent proof can score it."""
    counts, decisions, active = Counter(), [], {}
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
        key = (event['pid'], begin, f['Layout'], f['Format'])
        if action == 'start':
            active[key] = action
            continue
        if action not in ('direct', 'lost', 'proven'):
            continue
        expected, best = int(f['Expected']), int(f['Best'])
        previous = active.get(key)
        active[key] = action
        verified = (action == 'proven' and previous == 'start' and expected != 0xffffffff
                    and f['FlipKnown'] in ('1', 'true') and f['ByMovers'] in ('0', 'false'))
        decisions.append(dict(event=action, hint=hint, previous=previous, layout=f"{int(f['Layout']):016x}",
                              turned=f['Turned'] in ('1', 'true'),
                              format=int(f['Format']), expected=expected, best=best, pairs=int(f['Pairs']),
                              skipped=int(f['Skipped']), start=begin, end=t, elapsed_ms=(t - begin) * 1000 / hz,
                              mismatch=best != expected if verified else None))
    errors = {}
    for hint in sorted({d['hint'] for d in decisions}):
        group = [d for d in decisions if d['hint'] == hint]
        scored = [d['mismatch'] for d in group if d['mismatch'] is not None]
        errors[hint] = dict(verified=len(scored), mismatches=sum(scored),
                            mismatch_rate=sum(scored) / len(scored) if scored else None,
                            direct_losses=sum(d['event'] == 'lost' and d['previous'] == 'direct' for d in group))
    return dict(counts=dict(counts), outcomes=decisions, predictions=errors)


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
    return [dict(c, copies_per_frame=c['GpuCopies'] / c['WindowFrames'],
                 bytes_per_frame=c['GpuBytes'] / c['WindowFrames']) for c in totals.values() if c['WindowFrames']]


def consumers(events):
    counts, seen = Counter(), set()
    for event in events:
        if event['task'] != 'SceneConsumer':
            continue
        f = event['fields']
        key = (event['pid'], *(f[k] for k in ('Output', 'OutputDevice', 'OutputView', 'OutputGeneration',
                                             'Epoch', 'Sequence', 'Consumer')))
        if key not in seen:
            counts['/'.join((f['Consumer'], f['Motion'], f['Depth']))] += 1
            seen.add(key)
    return dict(counts)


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
                   stream=(f['Frontend'], f['Generation'], f['SourceEpoch']),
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
                events=trace['scene_events'], frames=list(application(trace, hwnd)), source_basis='application_entry_qpc')
    if (base / 'scene-feed.json').is_file():
        meta = read(base / 'scene-feed.json')
        if meta['plan']['options'].get('measure'):
            performance.verified_capture(base, 'measure')
            data['samples'] = meta['samples']
    return data


def archived(perf):
    # Only the original period's display receipts survive normal cleanup. No
    # raw CPU calls or display intervals across sample boundaries can be rebuilt.
    trace = perf['trace']
    if not trace['valid'] or perf.get('schema') != 'scene-feed-performance/1':
        raise ValueError('Invalid archived measurement')
    data = dict(identity={k: trace[k] for k in ('pid', 'qpc_frequency', 'session', 'sha256')},
                frames=[], events=[], source_basis=None, hwnd=trace['hwnd'], packets=[], partial=True)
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
    if not partial:
        # First *observed* consumption may be much later than activation. A
        # discovery receipt cannot attribute the effect to any particular rule.
        actual = [r['qpc'] for r in data['events'] if r['task'] == 'SceneConsumer'
                  and data['start'] <= r['qpc'] < data['end'] and r['fields']['Consumer'] in ('nr', 'sr', 'fg')
                  and (r['fields']['Motion'] in ('discovered', 'reconstructed') or r['fields']['Depth'] == 'discovered')]
        direct = [d['end'] for d in data['learning']['outcomes'] if d['event'] == 'direct']
        for label, anchors in (('first_observed', actual), ('first_direct', direct)):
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
                                  format=d['format'], turned=d['turned']))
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
    data['learning'] = None if data.get('partial') else motion(events, data['start'], data['end'], hz)
    spans = windows(data, extra, focus_ms)
    markers = [w for w in spans if w['kind'] != 'capture']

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
        metrics = {k: (whole or {}).get(k) for k in ('p99_ms', 'p999_ms', 'stutters', 'stutter_ms')}
        metrics.update(base_fps=((src or {}).get('cadence') or {}).get('fps'), display_fps=(whole or {}).get('fps'))
        segment = dict(window=w, seconds=(b - a) / hz, metrics=metrics, source=src, display=display,
                       cameras=cameras(events, a, b) or None,
                       consumers=consumers(r for r in events if a <= r['qpc'] < b) or None)
        p = measured.get(w['name'])
        if p:
            if (p['start'], p['end']) != (a, b):
                raise ValueError('Original performance window changed')
            # Preserve the original period and clock choice, including any failed checks.
            segment['performance'] = {k: p.get(k) for k in ('clock_check', 'content_cadence', 'base_cadence',
                                                           'cpu_percent_one_logical', 'board', 'gpu_busy_ms')}
            metrics['power_w'] = ((p.get('board') or {}).get('power_w') or {}).get('mean')
        periods[w['name']] = segment
    missing = sorted({'capture', 'first_observed', 'first_direct', 'learning', 'stable', 'turn', 'load', 'shader_compile'}
                     - {w['kind'] for w in spans})
    return dict(schema='scene-feed-cost/1', identity=data['identity'], bridge=data.get('bridge'),
                source_basis=data['source_basis'] if data['frames'] else None,
                threshold_ms=threshold, first_radius_ms=focus_ms, missing_windows=missing,
                learning=data['learning'], periods=periods)


def reduce(run, args, scratch):
    perf_path = run / 'scene-feed-performance.json'
    perf = read(perf_path) if perf_path.is_file() else None
    if (run / 'bridge-analysis.json').is_file():
        data = bridge(run, args.observe, args.reader, scratch)
    elif perf and not (args.etl or args.npm1 or (run / 'capture-review/vfg-display.etl').is_file()):
        data = archived(perf)
    else:
        data = native(run, args, scratch, perf)
    result = analyze(data, args.stutter_ms, args.focus_ms, read(args.windows) if args.windows else None, perf)
    return result, perf


def compare(left, right, varied):
    a, first = left
    b, second = right
    match = (performance.compare(first, second, varied) if first and second else
             dict(matched_recorded_conditions=False, unknown=['no_matched_performance_baselines']))
    deltas, matched = {}, {}
    def signature(w):
        if w['kind'] == 'learning':
            return tuple(w.get(k) for k in ('layout', 'format', 'turned', 'verdict'))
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
        deltas[key] = {k: y['metrics'][k] - v for k, v in x['metrics'].items()
                       if v is not None and y['metrics'].get(k) is not None}
    return dict(conditions=match, corresponding_windows=matched, second_minus_first=deltas)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run', required=True, type=Path)
    parser.add_argument('--reader', type=Path, default=ROOT / '.local/game-test/read-vfg-etl.exe')
    parser.add_argument('--monitor', type=Path, default=ROOT / 'build/dev-control/Release/NR-Nexus/monitor/nexus-presentmon.exe')
    for option in ('windows', 'observe', 'npm1', 'etl', 'compare-with', 'other-windows', 'other-observe', 'output'):
        parser.add_argument('--' + option, type=Path)
    parser.add_argument('--stutter-ms', type=float, default=33.333)
    parser.add_argument('--focus-ms', type=float, default=500)
    parser.add_argument('--vary', action='append', default=[])
    args = parser.parse_args()
    if not args.compare_with and (args.vary or args.other_windows or args.other_observe):
        parser.error('Comparison options require --compare-with')
    with project_temporary_directory() as folder:
        first = reduce(args.run.resolve(strict=True), args, Path(folder))
        result = first[0]
        if args.compare_with:
            args.observe, args.windows, args.etl, args.npm1 = args.other_observe, args.other_windows, None, None
            scratch = Path(folder) / 'second'
            scratch.mkdir()
            second = reduce(args.compare_with.resolve(strict=True), args, scratch)
            result = dict(first=first[0], second=second[0], comparison=compare(first, second, args.vary))
    text = json.dumps(result, indent=2, allow_nan=False)
    if args.output:
        with args.output.open('x', encoding='utf-8') as stream:
            stream.write(text + '\n')
    else:
        print(text)


if __name__ == '__main__':
    main()
