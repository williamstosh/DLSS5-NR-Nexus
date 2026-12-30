"""Read-only comparison of sealed Scene Feed trials and their reduced timing reports."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import re
from statistics import median


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def read(path):
    if not path.is_file():
        raise ValueError('missing ' + path.name)
    return json.loads(path.read_bytes())


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, allow_nan=False).encode()).hexdigest()


def one_file(values, name):
    matches = [value for path, value in values.items() if Path(path).name.lower() == name.lower()]
    require(len(matches) == 1 and re.fullmatch('[0-9a-f]{64}', matches[0]), 'missing or ambiguous ' + name)
    return matches[0]


def verify_lifecycle(folder):
    life = read(folder / 'artifact-lifecycle.json')
    require(life['status'] == 'Passed' and not life['cleanupErrors']
            and all(life['captureCleanupChecks'][k] is True
                    for k in ('collectorsStopped', 'gameExited', 'originalsRestored')), 'incomplete cleanup')
    return life


def verify_guard(game):
    guard = read(game / 'guard-complete.json')
    require(all(guard[k] is True for k in ('verified', 'owned_process_exited', 'collectors_stopped')),
            'guard did not verify exit')
    return guard


def verify_restore(root, game, inputs):
    verified = read(root / 'verified.json')
    seal = inputs['seal']
    require(verified['seal'] == seal == digest({k: v for k, v in inputs.items() if k != 'seal'}),
            'changed input seal')
    require(verified['runner_result'] == 0 and verified['restored'] is True and verified['retained_unchanged'] is True,
            'runner or retained files unverified')
    restore = read(root / 'restoration.json')
    checks = restore['original_hashes_verified']
    require(restore['restored'] is True and not restore['errors'] and checks.keys() == inputs['original'].keys()
            and all(v is True for v in checks.values()), 'unverified original files')
    require(read(root / 'staged.json')['hashes'] == inputs['staged'], 'staged input mismatch')
    verify_lifecycle(root)
    verify_lifecycle(game)
    verify_guard(game)
    require(read(root / 'driver-after.json') == inputs['driver'], 'driver or screen not restored')


def driver_policy(root, inputs):
    """Check every journaled change. Compare the application preset separately from its inheritance."""
    original = inputs['driver']['profile']['settings']
    require(all(original[k]['status']['code'] == 0 for k in ('VSYNCMODE', 'FRL_FPS')), 'unknown frame policy')
    vsync, limit = original['VSYNCMODE']['value'], original['FRL_FPS']['value']
    folder = root / 'driver-ab'
    conditions = {}
    preset, origin = None, 'unrecorded'
    if 'driver_ab' in inputs:
        request = read(folder / 'before.json')
        applied = read(folder / 'applied.json')
        restored = read(folder / 'restored.json')
        before = request['before']
        require(request == inputs['driver_ab'] and request['exe'] == inputs['exe']
                and request['profile'] == inputs['driver']['profile']['profile'], 'different driver profile')
        require(restored['equal'] is True and not restored['conflicts'] and restored['layers'] == before,
                'unconfirmed profile restoration')
        require(before.keys() == applied.keys() == {'app', 'global', 'base'}
                and all(applied[k] == before[k] for k in ('global', 'base')), 'global or base profile changed')
        app = applied['app']
        require(before['app'].keys() == app.keys() == {'sr_override', 'sr_preset', 'vsync', 'limit'}
                and before['app']['vsync']['value'] == vsync and before['app']['limit']['value'] == limit,
                'driver snapshot mismatch')
        want = request['want']
        allowed = dict(sr_override=(1,), sr_preset=(11, 13), vsync=(0x08416747,), limit=(0,))
        require(all(k in allowed and type(v) is int and v in allowed[k] for k, v in want.items()),
                'unexpected driver edit')
        changes = {k: v for k, v in want.items() if (before['app'][k] or {}).get('value') != v}
        require(changes == request['changes'], 'driver edit list mismatch')
        for key, row in app.items():
            expected = (dict(location=0, predefined=False, value=changes[key])
                        if key in changes else before['app'][key])
            require(row == expected, 'unverified application profile edit')
        vsync, limit = app['vsync']['value'], app['limit']['value']
        if app['sr_override'] and app['sr_override']['value'] == 1 and app['sr_preset']:
            preset = app['sr_preset']['value']
            origin = 'application' if app['sr_preset']['location'] == 0 else 'inherited'
        conditions = dict(global_profile=applied['global'], base=applied['base'],
                          app={k: v['value'] if v else None for k, v in app.items() if k != 'sr_preset'})
    else:
        require(not folder.exists(), 'unbound driver journal')
    if limit:
        policy = 'fps_limit'
    elif vsync == 0x08416747:
        policy = 'vsync_off_no_driver_limit'
    elif vsync == 0x47814940:
        policy = 'vsync_on'
    else:
        policy = 'other_vsync'
    return dict(policy=policy, vsync=vsync, limit=limit, preset=preset, origin=origin, layers=conditions)


def verify_run(game, inputs, raw, report):
    target = read(game / 'target.json')
    owner = read(game / 'owned-process.json')
    trace = read(game / 'vfg-capture-receipt.json')
    capture = read(game / 'capture-complete.json')
    script = read(game / 'capture-script-result.json')
    summary = report['trace']
    base = report['baseline']
    plan = report['plan']
    require(report['schema'] == 'scene-feed-performance/1' and raw['complete'] is True
            and capture['completed'] is True and script['exit_code'] == 0 and trace['stopped'] is True,
            'incomplete capture')
    require(owner['pid'] == script['pid'] == capture['pid'] == summary['pid']
            and summary['process_created_filetime'] == owner['created'] and summary['hwnd'] == owner['hwnd']
            and all(owner[k] == raw['identity'][k] == trace[k] for k in ('pid', 'hwnd', 'created', 'path')),
            'process or window mismatch')
    require(summary['valid'] is True and not any(summary['losses'].values())
            and summary['session'] == trace['session'] == raw['trace']['session']
            and summary['sha256'] == trace['etl_sha256'] == raw['trace']['sha256']
            and summary['qpc_frequency'] == trace['qpc_frequency'] == raw['qpc_frequency']
            and report['providers_sha256'] == trace['providers_sha256'], 'trace identity or event loss')
    require(plan == raw['plan'] == inputs['request'] == read(game.parent / 'scene-feed-plan.json')
            and plan['mode'] == 'read' and plan['options']['measure'] is True
            and len(plan['samples']) == len(raw['samples']) == len(report['periods']) > 0,
            'measurement plan mismatch')
    scripts = inputs['scripts']
    require(report['script_sha256'] == raw['script_sha256'] == target['capture_script_sha256']
            == one_file(scripts, 'scene_feed_capture.py') and plan['options']['sampler_sha256']
            == one_file(scripts, 'scene_feed_performance.py') and one_file(scripts, 'scene-feed-plan.json')
            == hashlib.sha256((game.parent / 'scene-feed-plan.json').read_bytes()).hexdigest(), 'script identity mismatch')
    require(inputs['game'] == target['game'] == base['game'] and inputs['scene'] == target['steam_scene'] == base['scene']
            and inputs['build'] == target['steam_build_id'] == base['build'] and inputs['manifest'] == target['manifest_sha256']
            and target['save_sha256'] == base['save'] == inputs['original'][target['save_path']] and base['save']
            and inputs['expected'] == target['module_sha256'] == base['modules']
            and base['addon'] == target['addon_sha256'] == base['modules'][target['required_module']],
            'game, scene, save or build mismatch')
    require(raw['baseline'] == base and base['settings'] == raw['initial_state']['settings'] | base['requested']
            and all(v == base['settings'][k] for k, v in inputs['settings'].items() if k in base['settings']),
            'runtime settings mismatch')
    return trace


def extent(row, prefix):
    return [row[prefix + '_width'], row[prefix + '_height']]


def verify_method(sample, period, base, policy, percent):
    """Settings describe the request. Attribute execution only through live per-feature reports."""
    settings = base['settings']
    unified = 'NRSceneFeed' in settings
    enabled = settings.get('NRUnifiedDLSSSR' if unified else 'NRSceneTAA')
    require(type(enabled) is bool, 'missing SR or legacy TAA setting')
    first, last = (sample[side + '_dlss'] for side in ('before', 'after'))
    sr, end = first['sr'], last['sr']
    dx, dx_end = (sample[side]['dx11'] for side in ('before', 'after'))
    require(digest(first['settings']) == digest(last['settings']), 'SR settings changed')
    if unified:
        mode = settings.get('NRDLSSSRMode')
        require(settings['NRSceneFeed'] is True and type(mode) is int and 0 <= mode <= 7
                and base.get('comparison') in ('auto', 'estimated', 'native'), 'invalid Scene Feed reference controls')
        for controls in (base['requested'], first['settings']):
            require(isinstance(controls, dict) and controls.get('NRSceneFeed') is True
                    and controls.get('NRUnifiedDLSSSR') is enabled
                    and type(controls.get('NRDLSSSRMode')) is int and controls['NRDLSSSRMode'] == mode,
                    'unified SR controls changed')
    else:
        require('comparison' not in base and first['settings'].get('NRSceneTAA') is enabled,
                'legacy SR settings changed')
    for side, edge in (('before', first), ('after', last)):
        require(edge == period['dlss'][side] and edge['available'] is True
                and digest(sample[side]['requested']) == digest(base['requested'])
                and sample[side].get('comparison') == base.get('comparison'), 'missing or mismatched boundary')
        require(edge['sr']['active'] is enabled and edge['sr']['pending'] is False, 'SR inactive or pending')
    if not enabled:
        require(dx['commits'] == dx_end['commits'] and sr['successes'] == end['successes']
                and period['dlss']['scene_ngx_preset'] is None, 'unexpected SR execution in reference')
        return 'TAA', None
    require(period['dlss']['stable_scene_feature'] is True and period['dlss']['conflict'] is False
            and type(sr['token']) is int and sr['token'] > 0 and sr['token'] == end['token']
            and sr['source'] == end['source'] == 'Scene Feed' and sr['api'] == end['api'] == 'DX11',
            'unstable or conflicting Scene Feed identity')
    preset = sr['ngx_preset']
    require(preset in (11, 13) and end['ngx_preset'] == preset == period['dlss']['scene_ngx_preset']
            and (not policy['layers'] or policy['preset'] == preset), 'NGX or profile preset mismatch')
    require(end['successes'] > sr['successes'] and dx_end['commits'] > dx['commits'], 'no new SR delivery')
    for edge in (first, last):
        feature, driver = edge['sr'], edge['driver']
        require(edge['source'] in ('ngx', 'ngx_and_driver') and edge['reported_preset'] == preset
                and feature['render_confirmed'] is True and feature['requested']['enabled'] is True
                and feature['requested']['preset'] == edge['settings']['NRDLSSSRPreset'], 'unconfirmed SR request or report')
        require(driver['available'] is True and driver['failed'] is False and driver['ambiguous'] is False
                and driver['preset'] == preset and (driver['evaluated'] is True or driver['preset_overridden'] is True),
                'ambiguous or conflicting driver report')
    require(all(sr[k] == end[k] for k in ('requested', 'create_preset', 'create_quality', 'game_mode')),
            'SR creation settings changed')
    size = extent(sr, 'render')
    require(all(type(n) is int and n > 0 for n in size)
            and all(extent(row, 'render') == size and extent(row, 'output') == base['client']
                    for row in (sr, end, dx, dx_end)), 'SR and pass dimensions differ')
    if percent in (50, 100):
        require(all(a * 100 == b * percent for a, b in zip(size, base['client'])), 'INI and feature dimensions disagree')
    return ('K' if preset == 11 else 'M'), size


def verify_interval(sample, trace, motion, previous):
    start, end = sample['start'], sample['end']
    require(sample['complete'] is True and previous <= start < end <= trace['end_qpc'], 'invalid interval or overlap')
    for side in ('before', 'after'):
        evidence = sample[side + '_evidence']
        edge = sample[side + '_dlss']
        lo, hi = (previous, start) if side == 'before' else (end, trace['end_qpc'])
        require(lo <= evidence['read_qpc'] <= edge['begin_qpc'] <= edge['end_qpc']
                <= evidence['screenshot_begin'] <= evidence['screenshot_end'] <= hi, 'unbound boundary evidence')
    pulses = sample['inputs']
    require(motion in ('static', 'turn')
            and [p['dx'] for p in pulses] == ([] if motion == 'static' else [180] * 3 + [-180] * 3),
            'different motion plan')
    last = start
    for pulse in pulses:
        require(last <= pulse['begin_qpc'] <= pulse['end_qpc'] <= end, 'unbound camera input')
        last = pulse['end_qpc']


def timing(sample, period, trace, motion, previous):
    verify_interval(sample, trace, motion, previous)
    start, end, hz = period['start'], period['end'], trace['qpc_frequency']
    require(sample['start'] == start and sample['end'] == end and period['seconds'] == (end - start) / hz,
            'invalid interval or overlap')
    clock = period['clock_check']
    require(period['display_status'] == 'observed' and not clock['issues'] and clock['basis'] in ('hardware', 'os'),
            'unreliable endpoint clock')
    stamps = period['display_stamps']
    require(all(row[2] in ('H', 'O') and start <= row[0] <= row[1] < end for row in stamps),
            'endpoint outside measured interval')
    hw = [row[1] for row in stamps if row[2] == 'H']
    common = [row[5] for row in stamps] if clock['basis'] == 'os' else hw
    cadence = period['content_cadence']
    require(len(common) == len(stamps) == cadence['frames'] > 1 and all(start <= x < end for x in common)
            and all(x < y for x, y in zip(common, common[1:]))
            and math.isclose(cadence['fps'], hz * (len(common) - 1) / (common[-1] - common[0])),
            'invalid content cadence')
    hardware = period['domains']['hardware']
    require(hardware['receipts'] == len(hw), 'hardware receipt count mismatch')
    hardware_hz = None
    if len(hw) > 1 and not hardware['order_issues'] and hardware['nonrepeat']['reason'] is None:
        hardware_hz = hardware['event_cadence']['fps']
        require(math.isclose(hardware_hz, hz * (len(hw) - 1) / (hw[-1] - hw[0])), 'invalid hardware cadence')
    intervals = dispersion([(b - a) * 1000 / hz for a, b in zip(common, common[1:])])
    power = (period.get('board') or {}).get('power_w')
    cpu = period.get('cpu_percent_one_logical')
    return dict(seconds=period['seconds'], endpoint_fps=cadence['fps'], one_percent_low=cadence['one_percent_low'],
                endpoint_median_ms=intervals['median'], endpoint_mad_ms=intervals['mad'],
                p95_ms=cadence['p95_ms'], hardware_event_hz=hardware_hz, hardware_count=len(hw),
                os_only_count=len(stamps) - len(hw), cpu_one_logical_pct=cpu['mean'] if cpu else None,
                board_w=power['mean'] if power and period['power_status'] == 'whole_adapter_nvml'
                and period['gpu_status'] == 'matched' else None)


def settings_without_method(settings, base):
    switch = 'NRUnifiedDLSSSR' if 'NRSceneFeed' in base['settings'] else 'NRSceneTAA'
    return {k: v for k, v in settings.items() if k != switch}


def trial(root, ini_map):
    games = list(root.glob('plan-*/game'))
    require(len(games) == 1, 'expected one protected measurement')
    game = games[0]
    inputs = read(root / 'test-inputs.json')
    raw, report = read(game / 'scene-feed.json'), read(game / 'scene-feed-performance.json')
    base = report['baseline']
    require(inputs['id'] == root.name and re.fullmatch(r'[A-Za-z0-9_-]+', root.name), 'trial identity changed')
    verify_restore(root, game, inputs)
    policy = driver_policy(root, inputs)
    trace = verify_run(game, inputs, raw, report)
    scene = read(game / 'scene.json')
    require(read(game / 'result.json')['result'] == 'passed' and scene['saved_file_sha256'] == base['save']
            and scene['scene'] == base['scene'] and all(scene['identity'][k] == raw['identity'][k]
            for k in ('pid', 'created', 'hwnd', 'path')), 'scene receipt mismatch')
    modes = list(inputs['driver']['modes'].values())
    require(len(modes) == 1 and [modes[0]['width'], modes[0]['height']] == base['client']
            and modes[0]['nominal_hz'] > 0, 'ambiguous display mode')
    require(inputs['steam']['created'] > 0 and inputs['steam']['pid'] > 0 and inputs['steam']['path']
            and base['gpu'] and base['gpu']['device'] and (base['gpu']['luid_low'] or base['gpu']['luid_high']),
            'missing Steam session or GPU identity')
    active = inputs['original'] | inputs['staged']
    game_ini = one_file(active, 'GameUserSettings.ini')
    percent = ini_map.get(game_ini)
    require(type(percent) is int and percent > 0, 'independent game INI percentage unavailable')
    report_hash = hashlib.sha256((game / 'scene-feed-performance.json').read_bytes()).hexdigest()
    # The runner writes a different cache path for each run. Compare protected original settings, the
    # staging scripts, declared edits and live readbacks instead of equating generated configuration bytes.
    conditions = dict(
        session=digest(inputs['steam']), gpu=base['gpu'], driver=digest(inputs['driver']),
        game=base['game'], scene=base['scene'], build=base['build'], exe=inputs['exe'], save=base['save'],
        refs=digest(inputs['refs']), modules=digest(base['modules']), retained=digest(inputs['retained']),
        scripts=digest({k: v for k, v in inputs['scripts'].items() if Path(k).suffix == '.py'}),
        plan=report['plan'], providers=report['providers_sha256'], monitor=report['monitor_sha256'],
        exporter=report['trace']['exporter'], resolution=base['resolution'], client=base['client'],
        ini=digest({k: v for k, v in inputs['original'].items() if Path(k).suffix.lower() == '.ini'}),
        engine=one_file(active, 'Engine.ini'), game_ini=game_ini, percent=percent,
        declared=digest(settings_without_method(inputs['settings'], base)),
        settings=digest(settings_without_method(base['settings'], base)),
        drs=digest({k: v for k, v in policy.items() if k not in ('preset', 'origin')}))
    if 'comparison' in base:
        conditions['comparison'] = base['comparison']
    rows = []
    previous = trace['start_qpc']
    for index, (sample, period, motion) in enumerate(zip(raw['samples'], report['periods'], report['plan']['samples']), 1):
        require(period['name'] == sample['name'] == f'{index:02}-{motion}', 'different measurement sequence')
        for side in ('before', 'after'):
            stats = sample[side + '_evidence']['stats']
            require([stats['width'], stats['height']] == base['client'], 'screenshot client changed')
        metrics = timing(sample, period, trace, motion, previous)
        method, size = verify_method(sample, period, base, policy, percent)
        previous = sample['end']
        first = sample['before_dlss']
        sr = first['sr']
        driver_keys = ('quality_overridden', 'ratio_overridden', 'dlaa_overridden', 'quality', 'ratio')
        require(all(first['driver'][k] == sample['after_dlss']['driver'][k] for k in driver_keys),
                'driver mode or ratio changed')
        # Group on actual interval sequence and clock domain. The exact QPC duration stays in each row.
        identity = conditions | dict(interval=period['name'], duration=round(period['seconds'], 1),
                                     clock=period['clock_check']['basis'],
                                     controls=digest(settings_without_method(first['settings'], base)),
                                     mode_overrides=[first['driver'][k] for k in driver_keys])
        details = dict(game=base['game'], scene=base['scene'], build=base['build'], gpu_device=base['gpu']['device'],
                       driver_version=inputs['driver']['driver']['version_x100'], output=base['client'],
                       nominal_hz=modes[0]['nominal_hz'], policy=policy['policy'], frame_limit=policy['limit'],
                       percent=percent, ini_sha256=game_ini, interval=period['name'], clock=identity['clock'])
        if 'comparison' in base:
            details.update(comparison=base['comparison'], requested_mode=base['settings']['NRDLSSSRMode'])
        rows.append(dict(trial=root.name, method=method, render=size, metrics=metrics, details=details,
                         identity={k: digest(v) for k, v in identity.items()}, preset_origin=policy['origin'],
                         sr_request=sr['requested']['preset'], create_preset=sr['create_preset'],
                         create_quality=sr['create_quality'], ngx_preset=period['dlss']['scene_ngx_preset'],
                         game_mode=sr['game_mode'], report_sha256=report_hash))
    return trace['etl_sha256'], rows


def dispersion(values):
    values = [v for v in values if v is not None and math.isfinite(v)]
    center = median(values) if values else None
    return dict(n=len(values), median=center, mad=median(abs(v - center) for v in values) if len(values) > 1 else None)


def summarize(rows):
    groups = {}
    for row in rows:
        key = digest(row['identity'])
        group = groups.setdefault(key, dict(id=key, conditions=row['details'], methods={}))
        group['methods'].setdefault(row['method'], []).append(row)
    for group in groups.values():
        methods = group['methods']
        members = methods.get('K', []) + methods.get('M', [])
        for method, items in list(methods.items()):
            dimensions = {tuple(r['render'] or []) for r in items}
            methods[method] = dict(trials=[r['trial'] for r in items], samples=len(items),
                                   render=items[0]['render'] if len(dimensions) == 1 else None,
                                   metrics={k: dispersion([r['metrics'][k] for r in items]) for k in items[0]['metrics']})
        if not {'K', 'M'} <= methods.keys():
            group['reason'] = 'missing matched K or M'
        elif len({(tuple(r['render']), r['create_quality'], r['game_mode'], r['sr_request'], r['create_preset'])
                  for r in members}) != 1:
            group['reason'] = 'different SR input or creation request'
        elif any(r['preset_origin'] == 'unrecorded' for r in members):
            group['reason'] = 'profile layers not recorded'
        else:
            k, m = methods['K']['metrics'], methods['M']['metrics']
            group['m_minus_k'] = {name: m[name]['median'] - k[name]['median'] for name in k
                                  if k[name]['median'] is not None and m[name]['median'] is not None}
    return list(groups.values())


def compare(roots, ini_map):
    rows, rejected, seen = [], [], set()
    for root in roots:
        try:
            evidence, records = trial(root, ini_map)
            require(evidence not in seen, 'duplicate measurement trace')
            seen.add(evidence)
            rows.extend(records)
        except (KeyError, TypeError, IndexError, OSError, ValueError, ArithmeticError) as error:
            reason = str(error) if type(error) is ValueError else 'invalid or incomplete receipts'
            rejected.append(dict(trial=root.name if re.fullmatch(r'[A-Za-z0-9_-]+', root.name) else 'invalid',
                                 reason=reason))
    groups = summarize(rows)
    splits = []
    for k in (r for r in rows if r['method'] == 'K'):
        for m in (r for r in rows if r['method'] == 'M' and r['details']['interval'] == k['details']['interval']):
            differences = [name for name in k['identity'] | m['identity']
                           if k['identity'].get(name) != m['identity'].get(name)]
            if differences:
                splits.append(dict(k=k['trial'], m=m['trial'], interval=k['details']['interval'], different=differences))
    for row in rows:
        row['group'] = digest(row.pop('identity'))
    return dict(schema='scene-feed-comparison/1', groups=groups, rows=rows, rejected=rejected, separated=splits)


def markdown(report):
    def number(value):
        return f'{value:.2f}' if value is not None else '-'

    lines = ['| Trial | Policy | Output | INI | SR input | Interval | Method | n | Clock | Endpoints/s | MAD/s | '
             'Median ms | MAD ms | H events/s | Board W | CPU % |',
             '|---|---|---|---:|---|---|---|---:|---|---:|---:|---:|---:|---:|---:|---:|']
    for group in report['groups']:
        c = group['conditions']
        display = '{}x{} @ {} Hz'.format(*c['output'], c['nominal_hz'])
        for method, sample in sorted(group['methods'].items()):
            metrics = sample['metrics']
            values = [metrics['endpoint_fps']['median'], metrics['endpoint_fps']['mad']]
            values.extend(metrics[k]['median'] for k in
                          ('endpoint_median_ms', 'endpoint_mad_ms', 'hardware_event_hz', 'board_w', 'cpu_one_logical_pct'))
            render = '{}x{}'.format(*sample['render']) if sample['render'] else '-'
            fields = [', '.join(sample['trials']), c['policy'], display, str(c['percent']) + '%', render, c['interval'],
                      method, str(sample['samples']), c['clock'], *map(number, values)]
            lines.append('| ' + ' | '.join(fields) + ' |')
    lines += ['', 'Endpoint cadence uses the indicated clock. H events are hardware VSync receipts.',
              'OS endpoints can exceed the display refresh rate. CPU uses one logical processor as 100%.',
              'MAD/s measures variation between trials. Timing MAD in ms measures variation within a trial.', '']
    for group in report['groups']:
        members = ', '.join(t for m in group['methods'].values() for t in m['trials'])
        delta = group.get('m_minus_k')
        note = f"M minus K {delta['endpoint_fps']:+.2f} endpoints/s" if delta else group['reason']
        lines.append(f"- {members} ({group['conditions']['interval']}) / {note}")
    for failure in report['rejected']:
        lines.append(f"- Rejected {failure['trial']} / {failure['reason']}")
    return '\n'.join(lines)


def capture_receipts(game):
    raw = read(game / 'scene-feed.json')
    target = read(game / 'target.json')
    owner = read(game / 'owned-process.json')
    capture = read(game / 'capture-complete.json')
    script = read(game / 'capture-script-result.json')
    result = read(game / 'result.json')
    require(result['result'] == 'passed' and capture['completed'] is True and script['exit_code'] == 0
            and owner['pid'] == capture['pid'] == script['pid']
            and raw['script_sha256'] == target['capture_script_sha256']
            and all(owner[k] == raw['identity'][k] for k in ('pid', 'created', 'hwnd', 'path')),
            'unverified capture')
    return raw, target, owner, result


def acceptance_receipts(wrapper, game, result):
    receipt = read(wrapper / 'receipt.json')
    guard = verify_guard(game)
    life = read(wrapper / 'artifact-lifecycle.json')
    child = verify_lifecycle(game)
    attempt, = read(game / 'attempts.json')
    require(attempt['result'] == 'passed' and Path(attempt['directory']) == game.resolve()
            and attempt['error'] is None and attempt['parent_problem'] is None
            and result['safe_exit'] == 'script_exit_requested_process_exit_confirmed'
            and result['guard'] == 'verified_original_hashes_and_released'
            and result['capture_hold'] == 'completed_by_signal' and result['save_load'] == 'script_exact_save_loaded_gameplay_ready'
            and life['status'] == 'Passed' and not life['cleanupErrors']
            and life['runId'] and receipt['capture_run_owner_id'] == life['runId'] == child['captureOuterOwner']
            and receipt['installation_verified'] is receipt['test_changes_restored'] is receipt['restored'] is True
            and receipt['install_only'] is receipt['candidate_retained'] is False and receipt['test_exit_code'] == 0,
            'unverified exit or restoration')
    test = receipt['sr_test']
    before = read(game / 'restorable-settings/before.json')
    after = read(game / 'restorable-settings/after.json')
    original = {Path(x['path']): x['sha256'].lower() for x in receipt['original_files']}
    require(len(original) == len(receipt['original_files']) and test['original_bytes_restored'] is True
            and test['restored_sha256'].lower() == one_file(original, 'dx12user.settings')
            and len(before) == len(after) == len({x['path'] for x in after})
            and {x['path'] for x in before} == {x['path'] for x in after}
            and all(x['restored'] is True for x in after) and all(x['verified'] is True for x in before)
            and receipt['test_game_config_sha256'].lower() == one_file(
                {x['path']: (x['sha256'] or '').lower() for x in before}, 'dx12user.settings'), 'settings not restored')
    return receipt, guard, original


def verify_native_measurement(game, raw, target, probe, relevant):
    # Raw clock and identity only. No dependency on ETL retention, decoding or a performance report.
    trace = read(game / 'vfg-capture-receipt.json')
    require(trace['stopped'] is True and trace['session'] == raw['trace']['session'] and trace['session']
            and all(trace[k] == raw['identity'][k] for k in ('pid', 'created', 'hwnd', 'path'))
            and trace['qpc_frequency'] == raw['qpc_frequency'] and trace['start_qpc'] > 0
            and trace['etl_sha256'] == raw['trace']['sha256'] and re.fullmatch('[a-f0-9]{64}', trace['etl_sha256'])
            and Path(trace['etl']).name == raw['trace']['file'], 'unbound measurement clock')
    base, state = raw['baseline'], raw['initial_state']
    inventory = read(game / 'verified-module-identities.json')
    exe = Path(target['executable'])
    modules = {}
    for item in inventory['modules']:
        path = Path(item['path'])
        name = path.name.lower()
        if path == exe or name in base['modules']:
            require(item['hash_status'] == 'hashed' and re.fullmatch('[a-fA-F0-9]{64}', item['disk_sha256']),
                    'unverified module')
            modules.setdefault(name, []).append(item['disk_sha256'].lower())
    require(inventory['process'] == raw['identity'] and inventory['status'] == 'enumerated'
            and inventory['paths_truncated'] is False and modules.pop(exe.name.lower()) == [base['build']]
            and {k: sorted(v) for k, v in modules.items()} == base['modules'] and all(k in modules for k in relevant)
            and modules[target['required_module'].lower()] == [base['addon']] == [target['addon_sha256'].lower()],
            'measurement module mismatch')
    require(base['game'] == raw['game'] and base['scene'] == raw['scene'] and base['save'] == raw['save_sha256']
            and base['witcher']['upscaler'] == raw['game_upscaler']
            and base['witcher']['graphics_aa_mode'] == probe['graphics_aa_mode']
            and base['witcher']['debugger_sha256'] == target['debugger_cli_sha256']
            and base['resolution'] == state['identity']['resolution_hash']
            and digest(base['settings']) == digest(state['settings'] | base['requested'])
            and all(k not in state['settings'] or digest(state['settings'][k]) == digest(v)
                    for k, v in base['requested'].items()), 'measurement baseline changed')
    previous = trace['start_qpc']
    for sample, motion in zip(raw['samples'], raw['plan']['samples'], strict=True):
        verify_interval(sample, trace, motion, previous)
        previous = sample['after_evidence']['screenshot_end']
        for side in ('before', 'after'):
            stats = sample[side + '_evidence']['stats']
            require([stats['width'], stats['height']] == base['client']
                    and sample[side]['comparison'] == base['comparison'] in ('auto', 'estimated', 'native')
                    and digest(sample[side]['requested']) == digest(base['requested']), 'measurement controls changed')


def witcher_capture(root, *, measurement=False):
    """Accept the parent, prepared plan, or acceptance directory. Never open paths supplied in JSON."""
    plan = root.parent if root.name.startswith('acceptance-') else root
    if not plan.name.startswith('plan-'):
        plan, = root.glob('plan-*')
    wrapper, = plan.glob('acceptance-*')
    game, = (p.parent for p in (wrapper / 'game-runs').glob('*/target.json'))
    require(re.fullmatch(r'acceptance-\d{8}T\d{6}Z', wrapper.name)
            and (not root.name.startswith('acceptance-') or root == wrapper), 'invalid acceptance directory')
    request = plan / 'scene-feed-plan.json'
    digest = hashlib.sha256(request.read_bytes()).hexdigest()
    raw, target, owner, result = capture_receipts(game)
    options = raw['plan']['options']
    # None allows either sealed read plan for consumption. The performance reader still requires measure.
    measured = 'measure' in options if measurement is None else measurement
    if measured:
        require(options.keys() == {'measure', 'sampler_sha256'} and options['measure'] is True, 'unbound measurement')
    else:
        require(options.keys() <= {'sr_status', 'sampler_sha256', 'native_view'} and options.get('sr_status') is True
                and ('native_view' not in options or options['native_view'] is True), 'unbound SR plan')
    require(raw['plan'] == read(request) and raw['plan']['mode'] == 'read'
            and re.fullmatch('[a-f0-9]{64}', options['sampler_sha256']) and plan.name == 'plan-' + digest[:16],
            'unbound SR plan')

    receipt, guard, original = acceptance_receipts(wrapper, game, result)
    test = receipt['sr_test']
    process = read(game / 'automatic-capture-process.json')
    ready = read(game / 'capture-ready.json')
    probe = read(game / 'game-upscaler.json')
    state = raw['initial_state']
    loaded = read(game / 'loaded-modules.json')
    addon = Path(loaded['expected_path'])
    modules = [Path(p) for p in loaded['modules']]
    require(raw['game'] == target['game'] == 'witcher3' and target['app_id'] == '292030'
            and raw['scene'] == target['scenario'] == 'smoke'
            and target['addon_absent_control'] is False and raw['save_sha256'] == target['save_sha256']
            and any(x['verified'] is True and x['sha256'].lower() == raw['save_sha256']
                    for x in read(game / 'protected-files.json'))
            and re.fullmatch('[a-f0-9]{64}', raw['script_sha256'])
            and process['script'] == target['capture_script'] and process['sha256'] == raw['script_sha256']
            and owner == raw['identity'] == loaded['process'] == ready['identity'] and owner['path'] == target['executable']
            and str(owner['created']) == state['process_created'] and owner['pid'] == state['pid'] == probe['pid'] == ready['pid']
            and state['available'] is True and result['mod_load'] == 'loaded_path_and_disk_hash_confirmed'
            and re.fullmatch('[a-fA-F0-9]{64}', target['addon_sha256'])
            and addon == Path(owner['path']).parent / target['required_module'] and addon in original
            and loaded['matching_paths'] == [str(addon)] and modules.count(addon) == 1
            and receipt['candidate_sha256'].lower() == target['addon_sha256'].lower()
            == loaded['expected_sha256'].lower() == loaded['actual_sha256'].lower(), 'capture identity mismatch')
    runtime_hashes = {}
    for key, name in (('sr_runtime_test', 'nvngx_dlss.dll'), ('temporal_companion_test', 'nexus-temporal.dll')):
        binary = receipt[key]
        installed = Path(binary['installed_path'])
        runtime_hashes[installed] = binary['original_sha256'].lower()
        require(type(binary['reused']) is bool and installed == addon.parent / 'NR-Nexus' / name
                and re.fullmatch('[a-fA-F0-9]{64}', binary['sha256'])
                and runtime_hashes[installed] == (binary['sha256'].lower() if binary['reused'] else original[installed])
                and (key != 'temporal_companion_test' or installed in modules), 'unverified runtime deployment')
    flags = probe['enabled']
    applied = test['readback']
    require(flags == raw['game_upscaler'] and flags['dlss'] is True and all(type(flags[k]) is bool for k in ('dlss_fg', 'rr'))
            and receipt['requested_sr_only'] is False
            and receipt['requested_game_dlssg'] == ('On' if flags['dlss_fg'] else 'Off')
            and receipt['requested_game_dlssrr'] in (None, 'On' if flags['rr'] else 'Off')
            and applied['source'] == 'prelaunch_config_readback' and test['provider'] == 'DLSS'
            and test['nexus_settings']['NRIndependentFG'] == 0 and test['nexus_settings']['NRUnifiedDLSSSR'] == 1
            and all(applied['nexus_settings'][k] == str(v) for k, v in test['nexus_settings'].items())
            and all(applied['game_settings'][k] == v for k, v in test['game_settings'].items())
            and applied['game_settings']['DLSSGMode'] == str(int(flags['dlss_fg']))
            and applied['game_settings']['EnableDLSSRR'] == str(flags['rr']).lower(), 'game controls mismatch')
    relevant = ['sl.dlss.dll', 'nexus-temporal.dll']
    if flags['rr']:
        relevant.append('sl.dlss_d.dll')
    if flags['dlss_fg']:
        relevant.extend(('sl.dlss_g.dll', 'nvngx_dlssg.dll'))
    require(all(sum(p.name.lower() == name for p in modules) == 1 for name in relevant), 'unconfirmed SDK entry')

    if measured and measurement is None:
        verify_native_measurement(game, raw, target, probe, relevant)

    # Some local runners additionally seal original hashes and record an independent final check.
    root = plan.parent
    if (root / 'seal.json').exists() or (root / 'verified.json').exists():
        from datetime import datetime
        verified, seal = read(root / 'verified.json'), read(root / 'seal.json')
        hashes = {Path(x['Path']): x['Hash'].lower() for x in seal}
        require(len(hashes) == len(seal) and hashes[request.resolve()] == digest
                and all(re.fullmatch('[a-f0-9]{64}', value) for value in hashes.values())
                and all(hashes[p] == value for p, value in runtime_hashes.items())
                and hashes[Path(process['script'])] == raw['script_sha256'] and raw['save_sha256'] in hashes.values()
                and all(hashes[p] == value for p, value in original.items())
                and verified['accepted'] is True and verified['changed'] == [] and Path(verified['run']) == game.resolve()
                and verified['candidate'].lower() == receipt['candidate_sha256'].lower()
                and verified['requested'] == applied and verified['effective'] == flags and verified['exit'] == result['safe_exit']
                and all(verified['guard'][k] == guard[k] for k in ('verified', 'owned_process_exited', 'collectors_stopped'))
                and datetime.fromisoformat(verified['guard']['time']) == datetime.fromisoformat(guard['time'])
                and all(verified['modules'].count(name) == 1 for name in relevant), 'changed supplementary evidence')
        if (root / 'manifest.json').is_file():
            manifest = read(root / 'manifest.json')
            require(Path(receipt['manifest']) == (root / 'manifest.json').resolve()
                    and manifest['candidate_dll']['copy']['sha256'].lower() == receipt['candidate_sha256'].lower()
                    and manifest['candidate_temporal_companion']['sha256'].lower() == receipt['temporal_companion_test']['sha256'].lower()
                    and manifest['game_dlss_g'] == receipt['requested_game_dlssg'], 'changed manifest')
        if (root / 'preflight.json').is_file():
            preflight = read(root / 'preflight.json')
            require(all(preflight[k] == target[k] for k in ('game', 'app_id', 'save_sha256', 'capture_script_sha256'))
                    and preflight['addon_sha256'].lower() == original[addon], 'changed preflight')
    return raw, test['nexus_settings']


def consumption(roots):
    """Read sealed captures directly. No ETL, INI percentage or game-specific method constraint."""
    from scene_feed_consumption import extract

    trials, rejected = [], []

    def collect_trial(index, report):
        conflicts = any(w.get('native_call', {}).get('scope') == 'sdk_only' for w in report['windows'])
        failed = any(w.get('status') == 'rr_failed' for w in report['windows'])
        if failed or conflicts or any('busy_edges' in w for w in report['windows']):
            reason = 'rr_failed' if failed else 'native_window_conflict' if conflicts else 'busy_snapshot'
            rejected.append(dict(index=index, reason=reason, observations=report['windows']))
        else:
            trials.append(dict(index=index, **report))

    for index, root in enumerate(roots, 1):
        try:
            if not (root / 'test-inputs.json').exists():
                raw, settings = witcher_capture(root, measurement=None)
                report = extract(raw, native_settings=settings)
                collect_trial(index, report)
                continue
            game, = root.glob('plan-*/game')
            inputs = read(root / 'test-inputs.json')
            verify_restore(root, game, inputs)
            raw, target, _, _ = capture_receipts(game)
            path = game.parent / 'scene-feed-plan.json'
            require(inputs['id'] == root.name, 'trial mismatch')
            require(raw['plan'] == inputs['request'] == read(path)
                    and one_file(inputs['scripts'], path.name) == hashlib.sha256(path.read_bytes()).hexdigest()
                    and raw['script_sha256'] == target['capture_script_sha256']
                    == one_file(inputs['scripts'], 'scene_feed_capture.py')
                    and raw['game'] == target['game'] == inputs['game']
                    and raw['scene'] == target['steam_scene'] == inputs['scene']
                    and target['module_sha256'] == inputs['expected'], 'changed capture')
            options = raw['plan']['options']
            if 'profile_slots' in options:
                scope = target['profile_slot_scope']
                final = read(root / 'slot-verified.json')
                require(scope['plan_sha256'] == one_file(inputs['scripts'], path.name)
                        and all(scope[k] == final[k] for k in ('plan_sha256', 'volume', 'file_id')),
                        'changed Profile Slot scope')
            if options.get('measure') or ('profile_slots' in options and options.get('sr_status')):
                require(options['sampler_sha256'] == one_file(inputs['scripts'], 'scene_feed_performance.py'),
                        'changed measurement helper')
            collect_trial(index, extract(raw))
        except (KeyError, TypeError, AttributeError, IndexError, OSError, ValueError, ArithmeticError):
            # Filesystem and decoder errors can contain the original path or input bytes.
            rejected.append(dict(index=index, reason='incomplete_or_unverified_capture'))
    return dict(schema='scene-feed-consumption/1', scope='between_reads', trials=trials, rejected=rejected)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trials', nargs='+', type=Path, help='Protected trial roots or a Witcher 3 plan or acceptance directory for --consumption')
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--ini-map', type=Path, help='Verified GameUserSettings.ini SHA-256 to percent JSON')
    action.add_argument('--consumption', action='store_true',
                        help='Summarize observed NR stages and SR/FG consumers between DEV reads as JSON')
    parser.add_argument('--format', choices=('json', 'markdown'), default='json')
    args = parser.parse_args()
    if args.consumption:
        if args.format != 'json':
            parser.error('--consumption supports JSON only')
        report = consumption(args.trials)
        print(json.dumps(report, indent=2, allow_nan=False))
        return 1 if report['rejected'] else 0
    ini_map = read(args.ini_map)
    if not isinstance(ini_map, dict):
        parser.error('Expected an object mapping INI hashes to percentages')
    report = compare(args.trials, ini_map)
    print(markdown(report) if args.format == 'markdown' else json.dumps(report, indent=2, allow_nan=False))
    return 1 if report['rejected'] else 0


if __name__ == '__main__':
    raise SystemExit(main())
