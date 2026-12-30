"""Summarize DEV boundary reads without emitting paths, settings or raw capture data."""
import re


def number(value):
    return type(value) is int and value >= 0


def positive(value):
    return number(value) and value > 0


def size(row, prefix=''):
    values = [row.get(prefix + axis) for axis in ('width', 'height')]
    return values if all(map(positive, values)) else None


def guides(row):
    allowed = ('game', 'native', 'reconstructed', 'discovered', 'estimated', 'nvof', 'amd', 'neutral', 'plane', 'none')
    return {key: row[key] if row.get(key) in allowed else 'unknown' for key in ('motion', 'depth')}


def increment(first, last, key):
    a, b = first.get(key), last.get(key)
    if not number(a) or not number(b):
        return dict(status='unavailable')
    if b < a:
        return dict(status='counter_reset')
    return dict(status='advanced' if b > a else 'not_observed', delta=b - a)


def freshness(first, last, bounds):
    # NR timestamps and output timestamps share QPC, their sequences do not.
    for key in ('sequence', 'observed_ns'):
        a, b = first.get(key), last.get(key)
        if not number(a) or not positive(b):
            return 'unavailable'
        if b <= a:
            return 'stale' if b == a else 'regressed'
    if bounds is None:
        return 'missing_clock'
    begin, prior_end, end, hz = bounds
    if (first['observed_ns'] * hz > prior_end * 10**9
            or not begin * 10**9 < last['observed_ns'] * hz <= end * 10**9):
        return 'outside_reads'
    return None


def pass_receipts(result, first, last, bounds):
    """Accepted totals span the interval. Binding evidence is limited to the latest reported group."""
    if 'passes' not in first and 'passes' not in last:
        return
    if (not positive(first.get('source_generation')) or first['source_generation'] != last.get('source_generation')
            or not number(first.get('group')) or not positive(last.get('group')) or first['group'] >= last['group']):
        result['pass_status'] = 'source_or_group_changed'
        return
    before, after = first.get('passes'), last.get('passes')
    if (not isinstance(before, list) or not isinstance(after, list) or len(before) != len(after)
            or not 1 <= len(after) <= 4):
        result['pass_status'] = 'unavailable'
        return
    rows = []
    for ordinal, (a, b) in enumerate(zip(before, after), 1):
        count = increment(a, b, 'accepted')
        if (not all(positive(row.get('pass')) and row['pass'] == ordinal for row in (a, b)) or 'delta' not in count):
            result['pass_status'] = 'counter_mismatch'
            return
        if not count['delta']:
            continue
        seq, stamp = b.get('sequence'), b.get('observed_ns')
        row = {'pass': ordinal, 'delta': count['delta']}
        if (b.get('succeeded') is True and positive(seq) and first['sequence'] < seq <= last['sequence']
                and positive(stamp) and first['observed_ns'] < stamp <= last['observed_ns']
                and stamp * bounds[3] > bounds[0] * 10**9 and type(b.get('guides_accepted')) is bool):
            row['last'] = dict(sequence=seq, guides_accepted=b['guides_accepted'])
            if b['guides_accepted']:
                row['last'].update(guides(b))
        rows.append(row)
    if sum(row['delta'] for row in rows) != result['delta']:
        result['pass_status'] = 'counter_mismatch'
        return
    result['passes'] = rows


def nr_reader(feed, output):
    """The ordered reader belongs to the application frame, not the NR Evaluate or SR token clock."""
    sr = (feed.get('dx12') or {}).get('sr') or {}
    matches = [w for w in sr.get('windows', []) if w.get('generation') == output['generation']]
    if len(matches) != 1:
        return None
    window = matches[0]
    reader = window.get('present_work', {}).get('nr_reader')
    if not reader:
        return None
    if (window.get('fresh') is not True or window.get('output') != size(output)
            or not positive(window.get('generation')) or not positive(window.get('sequence')) or not positive(reader.get('sequence'))
            or window.get('sequence') != output['sequence'] or reader.get('same_sequence') is not True
            or reader.get('sequence') != output['sequence']):
        return 'stale'
    if reader.get('picked') is False:
        return 'not_picked'
    if (reader.get('reason') != 'selected' or not positive(reader.get('sr_sequence'))
            or not all(reader.get(k) is True for k in ('picked', 'in_window', 'reader', 'forwarded'))
            or not positive(reader.get('candidate')) or not positive(reader.get('selected')) or reader['candidate'] != reader['selected']):
        return 'unverified'
    if reader.get('sdk_snapshot') is True:
        # The private read has its own proof of submission. Later application
        # color operations can be absent, multiple or unrelated to the clone.
        same = reader.get('same_queue')
        if (type(same) is not bool or type(reader.get('ordered_scene')) is not bool
                or (not same and reader.get('game_waited') is not True)
                or reader.get('single_view_submit') is not (same and not reader['ordered_scene'])):
            return 'unverified'
        return 'sdk_same_queue' if same else 'sdk_game_waited'
    if reader.get('single_sr') is not True:
        return 'unverified'
    if reader.get('single_view_submit') is True:
        if (reader.get('same_queue') is not True or reader.get('ordered_scene') is not False
                or any(type(reader.get(k)) is not int or reader[k] != 0 for k in ('ordered_capture', 'submitted_writes'))
                or type(reader.get('writes')) is not int or reader['writes'] < 0):
            return 'unverified'
        return 'single_view_submit'
    if (reader.get('ordered_scene') is not True
            or not all(positive(reader.get(k)) for k in ('ordered_capture', 'writes', 'submitted_writes'))
            or reader['selected'] != reader['ordered_capture'] or reader['submitted_writes'] != 1):
        return 'unverified'
    if reader.get('same_queue') is True:
        return 'same_queue'
    return 'game_waited' if reader.get('same_queue') is False and reader.get('game_waited') is True else 'unverified'


def compare_nr_plan(nr, output):
    if nr['status'] != 'advanced' or not {'motion_source', 'depth_source'} <= output.keys():
        return
    binding = nr['last']
    if binding['sequence'] != output['sequence']:
        nr['plan_status'] = 'different_frame'
        return
    plan = guides(dict(motion=output['motion_source'], depth=output['depth_source']))
    for field in ('motion', 'depth'):
        actual, expected = binding[field], plan[field]
        if actual == 'none' or 'unknown' in (actual, expected):
            verdict = 'unknown'
        elif actual == expected:
            verdict = 'match'
        elif actual in ('nvof', 'amd', 'estimated') and output.get('estimate_motion') is True:
            verdict = 'estimated'
        elif actual in ('neutral', 'plane'):
            verdict = 'fallback'
        else:
            verdict = 'mismatch'
        plan[field + '_comparison'] = verdict
    for key in ('estimate_motion', 'forced_flow'):
        if type(output.get(key)) is bool:
            plan[key] = output[key]
    nr['plan'] = plan


def stage(a, b, key, bounds):
    if any('nr_stages' not in edge for edge in (a, b)):
        return dict(status='unavailable')
    if any(edge['nr_stages'] is None for edge in (a, b)):
        return dict(status='busy')
    first, last = (edge['nr_stages'].get(key, {}) for edge in (a, b))
    if last.get('released') is True:
        return dict(status='released')
    result = increment(first, last, 'accepted')
    if (result['status'] == 'not_observed' and last['accepted'] and bounds
            and positive(last.get('observed_ns')) and last['observed_ns'] * bounds[3] <= bounds[0] * 10**9):
        return dict(status='stale', delta=0)
    if result['status'] != 'advanced':
        return result
    problem = freshness(first, last, bounds)
    if problem or first.get('released') is not False or last.get('released') is not False:
        return dict(status=problem or 'lifetime_changed')
    pass_receipts(result, first, last, bounds)
    accepted = last.get('guides_accepted')
    result['last'] = dict(sequence=last['sequence'], guides_accepted=accepted if type(accepted) is bool else None)
    if positive(last.get('pass')):
        result['last']['pass'] = last['pass']
    if last.get('guides_accepted') is True:
        result['last'].update(guides(last))
    if first['accepted']:
        result['pass_edges_differ'] = first.get('pass') != last.get('pass')
        if first.get('guides_accepted') is True and last.get('guides_accepted') is True:
            result['source_edges_differ'] = guides(first) != guides(last)
    return result


def consumer(a, b, key):
    first, last = (edge.get('consumers', {}).get(key, {}) for edge in (a, b))
    demand = [edge.get('demand', {}).get(key) for edge in (a, b)]
    result = increment(first, last, 'count')
    if result['status'] == 'not_observed' and all(x is False for x in demand):
        return dict(status='no_demand', delta=0)
    if result['status'] == 'not_observed' and last['count'] and last.get('recent') is False:
        return dict(status='stale', delta=0)
    if result['status'] != 'advanced':
        return result
    if not number(first.get('sequence')) or not positive(last.get('sequence')):
        return dict(status='unavailable')
    if not first['sequence'] <= a['sequence'] < last['sequence'] <= b['sequence']:
        return dict(status='sequence_mismatch')
    if last.get('recent') is not True:
        return dict(status='stale' if last.get('recent') is False else 'unavailable')
    result['last'] = dict(sequence=last['sequence'], **guides(last))
    if first['count'] and first.get('recent') is True:
        result['source_edges_differ'] = guides(first) != guides(last)
    if all(type(x) is bool for x in demand):
        result['demand_edges_differ'] = demand[0] != demand[1]
    return result


def outputs(a, b, bounds):
    edges = a.get('outputs'), b.get('outputs')
    if not all(isinstance(rows, list) and rows for rows in edges):
        return [dict(status='unavailable')]
    indexed = []
    for rows in edges:
        group = {}
        for row in rows:
            key = row.get('generation'), row.get('epoch')
            if not all(map(positive, key)) or key in group:
                return [dict(status='ambiguous_output')]
            group[key] = row
        indexed.append(group)
    before, after = indexed
    result = [] if before.keys() == after.keys() else [dict(status='generation_or_epoch_changed')]
    for key in sorted(before.keys() & after.keys()):
        first, last = before[key], after[key]
        problem = freshness(first, last, bounds)
        if problem or not size(first) or size(first) != size(last):
            result.append(dict(status=problem or 'size_unconfirmed'))
            continue
        result.append(dict(status='matched', generation=key[0], epoch=key[1], size=size(last),
                           sequence=last['sequence'], consumers={role: consumer(first, last, role)
                                                                for role in ('nr', 'sr', 'fg')}))
        nr = result[-1]['consumers']['nr']
        compare_nr_plan(nr, last)
        readers = [nr_reader(edge, row) for edge, row in ((a, first), (b, last))]
        if any(readers):
            result[-1]['nr_reader_edges'] = readers
    return result


def feature(sample, left, right):
    # The SR feature can process a game FSR/XeSS input with no Scene Feed SR demand.
    edges = [sample.get(side + '_dlss', {}) for side in (left, right)]
    if not all(edge.get('available') is True for edge in edges):
        return dict(status='unavailable')
    first, last = (edge.get('sr', {}) for edge in edges)
    if any(row.get('pending') is True for row in (first, last)):
        return dict(status='pending')
    if any(type(row.get(k)) is not bool for row in (first, last) for k in ('active', 'pending')):
        return dict(status='unavailable')
    if any(row['active'] is not True for row in (first, last)):
        return dict(status='inactive')
    if last.get('api') not in ('DX11', 'DX12', 'Vulkan') or last.get('source') not in ('FSR', 'XeSS', 'Scene Feed', 'DLSS'):
        return dict(status='entry_unknown')
    current = dict(api=last['api'], entry=last['source'])
    if positive(last.get('ngx_preset')) and last['ngx_preset'] <= 15:
        current['ngx_preset'] = last['ngx_preset']
    if last.get('render_confirmed') is True and size(last, 'render_') and size(last, 'output_'):
        current.update(render=size(last, 'render_'), output=size(last, 'output_'))
    if not positive(first.get('token')) or not positive(last.get('token')):
        return dict(status='identity_unknown', last=current)
    if first['token'] != last['token']:
        return dict(status='feature_changed', last=current)
    if any(first.get(k) != last.get(k) for k in ('api', 'source', 'create_quality', 'create_preset', 'ngx_preset',
                                                 'game_mode', 'ngx_preset_override')):
        return dict(status='entry_or_algorithm_changed', last=current)
    if ('render' not in current or first.get('render_confirmed') is not True
            or any(size(first, k + '_') != current[k] for k in ('render', 'output'))):
        return dict(status='size_unconfirmed', last=current)
    result = increment(first, last, 'successes')
    evaluations = increment(first, last, 'evaluations')
    if 'delta' in result and ('delta' not in evaluations or result['delta'] > evaluations['delta']
                              or any(row['successes'] > row['evaluations'] for row in (first, last))):
        return dict(status='counter_mismatch', last=current)
    return dict(result, last=current)


def busy_snapshot(feed):
    return (feed.get('nr_stages', False) is None and isinstance(feed.get('dx12'), dict)
            and feed['dx12'].get('sr', False) is None and isinstance(feed.get('outputs'), list))


def read_retry(sample, side):
    key = side + '_busy'
    if key not in sample:
        return False
    if not busy_snapshot(sample[key]):
        raise ValueError('invalid busy snapshot')
    return True


def read_clocks(raw):
    # Short reads have no *_evidence block. Pair only successful adjacent request/receipt records.
    records = raw.get('commands', [])
    spans = []
    keep = []
    for sample in raw.get('samples', ()):
        for side in ('before', 'after'):
            if read_retry(sample, side):
                if raw['plan']['options'].get('sr_status') is not True:
                    raise ValueError('unexpected busy retry')
                keep.append(False)
            keep.append(True)
    retry = False in keep
    seen = set()
    previous = None
    for i, (request, reply) in enumerate(zip(records, records[1:])):
        call = request.get('request', {})
        if call.get('op') == 'scene_feed' and call.get('action') == 'read':
            if (request.get('kind') != 'dev_control_request' or reply.get('kind') != 'dev_control_receipt'
                    or reply.get('ok') is not True or not call.get('id') or call['id'] != reply.get('id')):
                if retry:
                    raise ValueError('invalid read pair')
                return []
            if retry:
                if (len(spans) >= len(keep) or call['id'] in seen or reply.get('status', 'complete') != 'complete'
                        or spans and not keep[len(spans) - 1] and previous + 2 != i):
                    raise ValueError('unexpected read retry')
                seen.add(call['id'])
                previous = i
            spans.append((request['qpc'], reply['qpc']))
    if retry:
        if (len(spans) != len(keep) or any(not positive(a) or not positive(b) or a > b for a, b in spans)
                or any(a[1] > b[0] for a, b in zip(spans, spans[1:]))):
            raise ValueError('unbound busy retry')
        return [span for span, use in zip(spans, keep) if use]
    return spans


def slot_read(sample, step, ordinal, action, previous_end, first):
    # Compare the saved association, not volatile capabilities or player settings.
    state, saved = sample['profile'], step['after']
    start = step['end_qpc'] if first else previous_end
    if (step['action'] != action or not re.fullmatch(r'status|switch:[1-6]|restore:[1-3]', action)
            or not positive(sample['profile_step']) or sample['profile_step'] != ordinal
            or not all(map(positive, (step['begin_qpc'], step['end_qpc'], sample['begin_qpc'], sample['end_qpc'])))
            or first and not previous_end < step['begin_qpc'] <= step['end_qpc']
            or not start <= sample['begin_qpc'] < sample['end_qpc']):
        raise ValueError('invalid Profile Slot interval')
    for row in (state, saved):
        slot = row['active']
        if (row['isolated'] is not True or row['loaded'] is not True or row['dirty'] is not False
                or row['pending'] is not False or row['save_failed'] is not False
                or not number(row['serial']) or not number(row['revision'])
                or slot is not None and not (positive(slot) and slot <= 6)):
            raise ValueError('invalid Profile Slot state')
    if (any(state[k] != saved[k] for k in ('active', 'serial', 'revision', 'modified'))
            or action.startswith('switch:') and (state['active'] != int(action[-1]) or state['saved'] is not True)):
        raise ValueError('Profile Slot changed')
    return dict(step=ordinal, action=action, slot=state['active'], revision=state['revision'])


def sr_model(edge):
    """Configured request, creation hint and SDK feedback have different owners."""
    def label(value):
        return chr(64 + value) if positive(value) and value <= 15 else None

    sr, driver = edge['sr'], edge['driver']
    selected = edge['settings']['NRDLSSSRPreset']
    code = driver.get('preset')
    reported = (driver.get('available') is True and driver.get('failed') is False
                and driver.get('ambiguous') is False
                and (driver.get('evaluated') is True or driver.get('preset_overridden') is True))
    feedback = label(code) if reported else None
    return dict(configured='Recommended' if selected == 100 else label(selected),
                create_hint=label(sr.get('create_preset')), ngx=label(sr.get('ngx_preset')),
                driver=feedback, driver_preset=code if feedback else None, driver_scope='nvapi_process')


def native_journal(raw):
    """Bind each read and optional bounded observation to its own successful request."""
    records = iter(raw['commands'])
    seen = set()
    previous = 0

    measured = raw['plan']['options'].get('measure') is True

    def pair(op, action=None, detail=None, *, retry_marker=False):
        nonlocal previous
        request, reply = next(records, {}), next(records, {})
        call = request['request']
        lo, hi = request['qpc'], reply['qpc']
        busy = retry_marker and reply.get('reason') == 'runtime_busy'
        expected = 'complete' if op == 'scene_feed' else 'observed'
        accepted = reply['ok'] is True and reply['status'] == expected
        if retry_marker:
            accepted = (reply['ok'] is False and reply['status'] == 'rejected') if busy else (
                accepted and reply.get('reason') == 'sr_status')
        if (request['kind'] != 'dev_control_request' or reply['kind'] != 'dev_control_receipt'
                or call.keys() - {'id', 'op', 'action'} or call['op'] != op or call.get('action') != action
                or not isinstance(call['id'], str)
                or not call['id'] or call['id'] in seen or call['id'] != reply['id']
                or not accepted
                or not positive(lo) or not positive(hi) or not previous <= lo <= hi):
            raise ValueError('unbound command')
        seen.add(call['id'])
        if detail is not None:
            begin, end = detail['begin_qpc'], detail['end_qpc']
            if not positive(begin) or not positive(end) or not previous <= begin <= lo <= hi <= end:
                raise ValueError('invalid observation clock')
            if op == 'native_ui_alpha_preflight' and any(detail[k] != reply[k] for k in ('id', 'ok', 'status', 'reason')):
                raise ValueError('probe receipt mismatch')
            hi = end
        previous = hi
        return None if busy else (lo, hi)

    probe = raw['plan']['options'].get('native_view', False)
    if type(probe) is not bool or probe and raw['initial_state']['settings']['NeuralUplift'] is not False:
        raise ValueError('native view requires NR off')
    pair('status')
    previous_probe = None
    spans, results = [], []
    for sample in raw['samples']:
        if probe != ('native_view' in sample):
            raise ValueError('unexpected probe')
        result = None
        for side in ('before', 'after'):
            if measured:
                evidence = sample[side + '_evidence']
                reads = evidence['scene_reads']
                if (side + '_busy' in sample or not positive(reads) or reads > 3
                        or not positive(evidence['read_qpc']) or evidence['read_qpc'] < previous
                        or evidence['nr_stages_available'] is not isinstance(sample[side]['nr_stages'], dict)):
                    raise ValueError('unbound measurement read')
                previous = evidence['read_qpc']
            else:
                reads = 2 if read_retry(sample, side) else 1
            for _ in range(reads):
                lo, hi = pair('scene_feed', 'read')
            spans.append((lo, hi))
            if not busy_snapshot(sample[side]):
                ns = sample[side]['dx12']['sr']['sampled_ns']
                if not positive(ns) or not lo * 10**9 <= ns * raw['qpc_frequency'] <= hi * 10**9:
                    raise ValueError('invalid read clock')
            marker = sample[side + '_dlss']
            if measured:
                pair('status')
                begin, end = marker['begin_qpc'], marker['end_qpc']
                if not positive(begin) or not positive(end) or previous > begin:
                    raise ValueError('invalid measurement marker')
                previous = begin
                # A runtime_busy rejection permits another attempt inside this same marker interval.
                for _ in range(3):
                    if pair('sr_output_marker', 'status', retry_marker=True):
                        break
                else:
                    raise ValueError('no successful measurement marker')
                if previous > end:
                    raise ValueError('late measurement marker')
                previous = end
            else:
                pair('sr_output_marker', 'status', marker)
            if side == 'before' and probe:
                pair('status')
                previous_probe = native_probe(sample['native_view'], pair, previous_probe)
                result = dict(end=previous_probe['reason'], events=previous_probe['events'],
                              consumer_calls=previous_probe['consumer_calls'])
        results.append(result)
    if any(True for _ in records):
        raise ValueError('unexpected extra command')
    return spans, results


def native_probe(view, pair, previous):
    before, arm, status = view['before'], view['arm'], view['status']
    labels = ['before', 'arm', 'status'] + (['stop'] if status['active'] else [])
    if set(view) != set(labels):
        raise ValueError('unexpected probe steps')
    for label in labels:
        row = view[label]
        pair('native_ui_alpha_preflight', 'status' if label == 'before' else label, row)
        if (type(row['active']) is not bool or row['ok'] is not True
                or not all(number(row[k]) for k in ('generation', 'events', 'consumer_calls'))
                or row['consumer_calls'] > min(row['events'], 12) or row['events'] > 256
                or label != 'before' and row['generation'] != before['generation'] + 1):
            raise ValueError('unbound probe state')
    last = view[labels[-1]]
    if (before['active'] or not arm['active'] or arm['reason'] != 'observing' or arm['events']
            or previous and any(previous[k] != before[k] for k in ('generation', 'events', 'consumer_calls', 'reason'))
            or last['active'] or any(last[k] < status[k] for k in ('events', 'consumer_calls'))
            or status['active'] and (status['reason'] != 'observing' or last['reason'] != 'stopped')
            or not status['active'] and not (
                last['reason'] == 'consumer_limit' and last['consumer_calls'] == 12
                or last['reason'] == 'event_limit' and (last['events'] == 256 or last['consumer_calls'] == 12))):
        raise ValueError('unconfirmed probe termination')
    return last


def present_work(first, last):
    """Window-local work while the SDK is active, separate from instance and process samples."""
    if 'present_work' not in first and 'present_work' not in last:
        return dict(status='insufficient', reason='missing_counters')
    if first['generation'] != last['generation']:
        raise ValueError('different Present generations')
    steps = ('selected', 'guides', 'written', 'accepted')
    delta = {}
    for key in ('sdk_physical', 'sdk_base', *steps):
        start, end = first.get('present_work', {}).get(key), last.get('present_work', {}).get(key)
        if not number(start) or not number(end) or not start <= end < 2**64:
            raise ValueError('invalid Present counter')
        delta[key] = end - start
    if (any(edge['present_work']['sdk_base'] > edge['present_work']['sdk_physical'] for edge in (first, last))
            or delta['sdk_base'] > delta['sdk_physical']):
        raise ValueError('base without physical callback')
    if any(delta[key] for key in steps):
        return dict(status='work_observed', delta=delta)
    if not delta['sdk_physical']:
        return dict(status='insufficient', reason='no_physical_callbacks', delta=delta)
    # New base observations can be settled on the application path instead.
    return dict(status='no_work_observed', delta=delta)


def rr_process(first, last):
    """Process-wide RR counters. Finding an owner does not identify this window."""
    def delta(section, key):
        start, end = first[section], last[section]
        # Retain the old device-only check when both reads omit an optional counter.
        if key not in start and key not in end and key in ('exact', 'failures', 'rr_failed'):
            return None
        a, b = start.get(key), end.get(key)
        if not number(a) or not number(b) or not a <= b < 2**64:
            raise ValueError('invalid RR counter')
        return b - a

    return dict(ngx_successes=delta('ngx', 'rr_successes'), sl_successes=delta('sl', 'rr_ok'),
                ngx_failures=delta('rr', 'failures'), sl_failures=delta('sl', 'rr_failed'),
                routed=delta('rr', 'routed'), exact=delta('rr', 'exact'), device_only=delta('rr', 'device_only'))


def native_status(raw, sample, index, settings, feature_result):
    """DX12 process counters and the last instance are distinct. Never promote a last call to an output."""
    rr, fg = raw['game_upscaler']['rr'], raw['game_upscaler']['dlss_fg']
    first, last = (sample[side]['dx12']['sr'] for side in ('before', 'after'))
    if rr is True:
        counts = rr_process(first, last)
        if counts['ngx_failures'] or counts['sl_failures']:
            return dict(status='rr_failed', rr_process=counts)
        # Expanding beyond device-only requires both explicit failure deltas.
        if (counts['device_only'] + (counts['exact'] or 0) != counts['routed']
                or counts['exact'] and (counts['ngx_failures'] is None or counts['sl_failures'] is None)):
            raise ValueError('unverified RR routes')
    if type(rr) is not bool or type(fg) is not bool or feature_result['status'] != ('inactive' if rr else 'advanced'):
        raise ValueError('unexpected native SR session')
    rows = []
    for side in ('before', 'after'):
        feed, marker = sample[side], sample[side + '_dlss']
        sr = feed['dx12']['sr']
        ngx, ray, instance = sr['ngx'], sr['rr'], marker['sr']
        window, = sr['windows']
        epoch = None
        if feed['outputs'] != []:
            output, = feed['outputs']
            epoch = output['epoch']
            if (not positive(epoch) or size(output) != window['output']
                    or any(output[key] != window[key] for key in ('generation', 'sequence'))
                    or 'native_view' in sample and output['demand']['nr'] is not False):
                raise ValueError('inconsistent Scene Feed output')
        success = (ray if rr else ngx)['last_success_ns']
        token = ray['generation'] if rr else ngx['last_token']
        preset = marker['settings']['NRDLSSSRPreset']
        conflict = window['path'] == 'Present DLAA' and window['last_call'] is False
        if (feed['version'] != raw['initial_state']['version'] or marker['available'] is not True
                or not number(preset) or preset != settings.get('NRDLSSSRPreset', preset)
                or marker['settings']['NRUnifiedDLSSSR'] is not True or feed['requested']['NRUnifiedDLSSSR'] is not True
                or feed['requested']['NRIndependentFG'] != 0
                or not positive(token) or token != window['rr_generation' if rr else 'native_token']
                or not all(positive(window[k]) for k in ('generation', 'sequence'))
                or window['owner_match'] is not True or window['fresh'] is not True
                or not all(type(window[k]) is bool for k in ('current', 'game_sr'))
                or window['exact'] is not False or window['control_token'] != 0
                or not all(positive(t) and 0 <= sr['sampled_ns'] - t <= 250_000_000
                           for t in (success, window['returned_ns'], window['present_ns']))):
            raise ValueError('unbound native SR call')
        if rr:
            render, extent = ray['render'], ray['declared_output']
            if instance['active'] is not False or ray['size_valid'] is not True or window['native_token'] != 0:
                raise ValueError('invalid RR')
        else:
            render, extent = size(instance, 'render_'), size(instance, 'output_')
            if (window['rr_generation'] != 0
                    or instance['source'] != 'DLSS' or instance['api'] != 'DX12' or instance['token'] != token
                    or instance['requested']['preset'] != preset or instance['requested']['enabled'] is not True):
                raise ValueError('invalid DLSS SR')
        expected = 'Last Ray Reconstruction call' if rr else 'Last DLSS SR call'
        if conflict:
            if window['render'] != extent or render == extent:
                raise ValueError('unexpected Present dimensions')
        elif window['last_call'] is not True or window['path'] != expected or render != window['render']:
            raise ValueError('unknown window relation')
        if (not isinstance(render, list) or not isinstance(extent, list) or len(render) != 2 or len(extent) != 2
                or not all(positive(x) and positive(y) and x <= y for x, y in zip(render, extent))
                or extent != window['output']):
            raise ValueError('invalid render dimensions')
        model = None if rr else sr_model(marker)
        rows.append((token, window['generation'], epoch, render, extent, conflict, model))
    key, other = ('rr_successes', 'successes') if rr else ('successes', 'rr_successes')
    progress = increment(first['ngx'], last['ngx'], key)
    trace = 'rr' if rr else 'ngx'
    route = 'rr' if rr else 'route'
    stream = 'rr_ok' if rr else 'sr_ok'
    # Require the same success deltas across NGX, Streamline and the complete route breakdown.
    if index and not any(busy_snapshot(raw['samples'][index - 1][k]) for k in ('before', 'after')):
        prior = raw['samples'][index - 1]['after']['dx12']['sr']
        if prior['windows'][0]['generation'] == first['windows'][0]['generation']:
            present_work(prior['windows'][0], first['windows'][0])
        if first['ngx'][key] < prior['ngx'][key] or first['sampled_ns'] <= prior['sampled_ns']:
            raise ValueError('regressed capture')
    if (rows[0] != rows[1] or progress['status'] != 'advanced'
            or increment(first['sl'], last['sl'], stream) != progress
            or increment(first[route], last[route], 'routed') != progress
            or (not rr and increment(first[route], last[route], 'device_only') != progress)
            or increment(first['ngx'], last['ngx'], other)['status'] != 'not_observed'
            or last[trace]['last_success_ns'] <= first['sampled_ns']
            or last['windows'][0]['returned_ns'] <= first['sampled_ns']
            or last['windows'][0]['sequence'] <= first['windows'][0]['sequence']):
        raise ValueError('mixed or stale native SR window')
    result = dict(api='DX12', kind='RR' if rr else 'DLSS SR',
                  game_dlss_g=fg, process_success_delta=progress['delta'],
                  instance_success_delta=feature_result.get('delta'), scope='sdk_only' if conflict else 'last_call',
                  backbuffer_confirmed=False, controllable=False,
                  render=render, output=extent, ratio_percent=[round(x * 100 / y, 3) for x, y in zip(render, extent)],
                  model=model)
    if conflict:
        result.update(window_entry='Present DLAA', window_render=extent)
    report = dict(native_call=result, present_work=present_work(first['windows'][0], last['windows'][0]))
    if rr:
        report['rr_process'] = counts
    return report


def extract(raw, *, native_settings=None):
    plan = raw['plan']
    samples = raw['samples']
    hz = raw['qpc_frequency']
    actions = plan['options'].get('profile_slots')
    if actions is not None:
        if (not isinstance(actions, list) or not actions or plan['mode'] != 'read'
                or len(actions) != len(raw['profile_steps'])
                or plan['options'].keys() - {'profile_slots', 'confirm_restore', 'sr_status', 'sampler_sha256', 'slot_images'}):
            raise ValueError('invalid Profile Slot plan')
    if (raw.get('complete') is not True or not positive(hz) or plan['mode'] not in ('read', 'dx11')
            or not samples or len(samples) != len(plan['samples']) * (len(actions) if actions else 1)):
        raise ValueError('incomplete samples')
    measured = plan['options'].get('measure')
    toggle = 'toggle' in plan['options']
    if native_settings is not None:
        clocks, views = native_journal(raw)
    else:
        clocks = read_clocks(raw) if not measured and not toggle else []
    windows = []
    version = None
    for i, sample in enumerate(samples):
        group, offset = divmod(i, len(plan['samples']))
        motion = plan['samples'][offset]
        if (sample.get('complete') is not True or motion not in ('static', 'turn')
                or sample['name'] != f'{i + 1:02}-{motion}'):
            raise ValueError('sample mismatch')
        labels = ('before', 'after', 'restored') if toggle else ('before', 'after')
        spans = []
        for n, label in enumerate(labels):
            feed = sample[label]
            if feed['schema'] != 'scene-feed/1' or not re.fullmatch(r'v?\d+\.\d+\.\d+(?:-(?:dev|rc)\.\d+)?', feed['version']):
                raise ValueError('unsupported feed')
            if version and version != feed['version']:
                raise ValueError('version changed')
            version = feed['version']
            if measured or toggle:
                edge = sample[label + '_evidence']
                if measured:
                    marker = sample[label + '_dlss']
                    start, end = marker['begin_qpc'], marker['end_qpc']
                    if not (positive(start) and positive(end) and start <= end
                            and (end <= sample['start'] if n == 0 else sample['end'] <= edge['read_qpc'])
                            and sample['start'] < sample['end']):
                        raise ValueError('unbound SR observation')
                # A measured native read can have retries. Bind only the retained request/receipt pair.
                spans.append(clocks[i * 2 + n] if native_settings is not None else
                             (edge['read_qpc'], start if measured else edge['end_qpc']))
            elif len(clocks) == 2 * len(samples):
                spans.append(clocks[i * 2 + n])
        for j, (left, right) in enumerate(zip(labels, labels[1:])):
            bounds = None
            if spans:
                lo, hi = spans[j], spans[j + 1]
                if not all(map(positive, lo + hi)) or not lo[0] <= lo[1] < hi[0] <= hi[1]:
                    raise ValueError('invalid read order')
                bounds = lo[0], lo[1], hi[1], hz
            if actions:
                slot = slot_read(sample, raw['profile_steps'][group], group + 1, actions[group],
                                 samples[i - 1]['end_qpc'] if i else 0, offset == 0)
                if not spans or not sample['begin_qpc'] <= lo[0] < hi[1] <= sample['end_qpc']:
                    raise ValueError('unbound Profile Slot sample')
            a, b = sample[left], sample[right]
            if plan['options'].get('sr_status') or (measured and native_settings is not None):
                busy = [side for side in (left, right) if busy_snapshot(sample[side])]
                if busy:
                    windows.append(dict(sample=sample['name'], busy_edges=busy))
                    continue
            requested = 'unknown'
            if all(isinstance(edge.get('requested'), dict) for edge in (a, b)):
                changed = a['requested'] != b['requested'] or a.get('comparison') != b.get('comparison')
                requested = 'changed' if changed else 'equal_at_edges'
            windows.append(dict(sample=sample['name'], edges=[left, right], controls=requested,
                                stages={name: stage(a, b, name, bounds) for name in ('Render', 'Upscaled', 'Present')},
                                outputs=outputs(a, b, bounds), sr_feature=feature(sample, left, right)))
            if native_settings is not None:
                native = native_status(raw, sample, i, native_settings, windows[-1]['sr_feature'])
                if native.get('status') == 'rr_failed':
                    windows[-1] = dict(sample=sample['name'], **native)
                    continue
                windows[-1].update(native)
                if a['outputs'] == b['outputs'] == []:
                    windows[-1]['outputs'] = [dict(status='no_output_record')]
                if views[i] is not None:
                    windows[-1]['native_view'] = views[i]
            if actions:
                windows[-1]['profile'] = slot
    return dict(version=version, windows=windows)
