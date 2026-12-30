"""Opt-in Scene Feed measurement and offline reduction of the same protected ETL."""
import argparse
from collections import Counter
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

import bridge_metrics
import bridge_telemetry
import desktop
import runner
from static_capture import ROOT, read
import vfg_capture as vfg
import virtual_controller


PROVIDERS = (vfg.PROVIDERS
             + '{493C0E7B-43AE-4243-ACF2-9094D65DACB4} 0xffffffffffffffff 5\n'
             + '{AE4F8626-8265-40D1-A70B-11B64240E8E9} 0x1000000000000000 4\n'
             + '{0D216F06-82A6-4D49-BC4F-8F38AE56EFAB} 0xFFFFFFFFFFFFFFFF 5\n')


def active_3d_adapter(owner):
    """One bounded English GPU Engine counter query, outside the timed intervals."""
    import ctypes as ct

    class Value(ct.Structure):
        _fields_ = [('status', ct.c_uint32), ('busy', ct.c_double)]

    class Item(ct.Structure):
        _fields_ = [('name', ct.c_wchar_p), ('value', Value)]

    pdh = ct.WinDLL('pdh.dll', winmode=bridge_telemetry.SYSTEM32)
    query, counter = ct.c_void_p(), ct.c_void_p()
    if not desktop.same_process(owner) or pdh.PdhOpenQueryW(None, 0, ct.byref(query)):
        return None
    try:
        if (pdh.PdhAddEnglishCounterW(query, r'\GPU Engine(*)\Utilization Percentage', 0, ct.byref(counter))
                or pdh.PdhCollectQueryData(query)):
            return None
        time.sleep(.25)
        if pdh.PdhCollectQueryData(query):
            return None
        size, count = ct.c_uint32(), ct.c_uint32()
        args = (counter, 0x200, ct.byref(size), ct.byref(count))  # PDH_FMT_DOUBLE
        if (pdh.PdhGetFormattedCounterArrayW(*args, None) & 0xffffffff != 0x800007D2
                or not 0 < size.value <= 16 * 1024 * 1024):  # PDH_MORE_DATA
            return None
        block = ct.create_string_buffer(size.value)
        if (pdh.PdhGetFormattedCounterArrayW(*args, block) or count.value * ct.sizeof(Item) > len(block)
                or not desktop.same_process(owner)):
            return None
        rows = ((item.name, item.value.status, item.value.busy) for item in (Item * count.value).from_buffer(block))
        return unique_engine(owner['pid'], rows)
    finally:
        pdh.PdhCloseQuery(query)


def unique_engine(pid, rows):
    adapters = set()
    for name, status, busy in rows:
        match = re.fullmatch(rf"pid_{pid}_luid_0x([a-f\d]{{8}})_0x([a-f\d]{{8}})"
                             r"_phys_\d+_eng_\d+_engtype_3D(?:#\d+)?", name or '', re.I)
        if match:
            if status not in (0, 1) or not 0 <= busy <= 100:
                return None
            if busy > 0:
                adapters.add(tuple(part.lower() for part in match.groups()))
    return adapters.pop() if len(adapters) == 1 else None


def runtime_identity(target, owner):
    # A game can probe several adapters during startup. Only the active NR device identifies the sensor.
    log = Path(target.get('ordinary_runtime_directory') or Path(owner['path']).parent) / 'ReShade.log'
    if not log.is_file() or log.stat().st_mtime_ns // 100 + 116444736000000000 < owner['created']:
        return None
    with log.open('rb') as stream:
        text = stream.read(32 * 1024 * 1024).decode('utf-8-sig', errors='replace')
    if ("into '" + owner['path'] + "'").casefold() not in text.partition('\n')[0].casefold():
        return None
    devices = set(re.findall(r'NR runtime GPU identity for active device LUID ([\da-fA-F]{8}):([\da-fA-F]{8}): '
                             r'NVIDIA GPU device (0x[\da-fA-F]+)', text))
    if not devices:
        # NR Off omits the NGX identity. Discard every earlier load used for adapter probes.
        _, registered, current = text.rpartition('Registered add-on "NR Nexus"')
        current = current.partition('Unregistered add-on "NR Nexus"')[0]
        active = set(re.findall(r'\bactive_luid=([\da-fA-F]{8}):([\da-fA-F]{8})\b', current))
        windows = re.findall(r'CreateSwapChainForHwnd\([^\r\n)]*\bhWnd = ([\da-fA-F]+),', current)
        if (not registered or len(windows) != 1 or int(windows[0], 16) != owner['hwnd']
                or not re.search(r'\bNR-VERDICT v\d+ .*?\bpresents=[1-9]\d* .*?\bapi=d3d1[12]\b', current)):
            return None
        if (not active and target.get('game') == 'witcher3' and os.getenv('NR_NEXUS_BRIDGE_TELEMETRY') != '0'):
            # The startup probe may have unloaded before the actual swapchain was created.
            try:
                adapter = active_3d_adapter(owner)
            except (AttributeError, OSError, ValueError):
                return None
            if adapter:
                active.add(adapter)
        if len(active) != 1:
            return None
        high, low = active.pop()
        device = None
    elif len(devices) == 1:
        high, low, device = devices.pop()
    else:
        return None
    high, low = int(high, 16), int(low, 16)
    if high >= 2**31:
        high -= 2**32
    if device is None:
        try:
            # The same NVIDIA PCI identity is matched uniquely to NVML by bridge_telemetry.gpu_reader.
            device_id = bridge_telemetry.adapter_address(low, high)[3] >> 16
        except (OSError, AttributeError, ValueError):
            return None
    else:
        device_id = int(device, 16)
    return dict(luid_high=high, luid_low=low, device=device_id)


def witcher_baseline(out, target, owner):
    loaded = read(out / 'loaded-modules.json')
    checked = read(out / 'verified-module-identities.json')
    save = read(out / 'load-state.json')
    probe = read(out / 'game-upscaler.json')
    exe = Path(owner['path'])
    addon = exe.parent / target['required_module']
    if (target['scenario'] != 'smoke' or target['app_id'] != '292030' or target['control_backend'] != 'script'
            or target['addon_absent_control'] is not False or target.get('witcher_upscaler_probe') is not True
            or save['result'] != ['state', 'gameplay_ready'] or not target['save_sha256']
            or save['save_sha256'] != target['save_sha256'] or probe['pid'] != owner['pid']
            or loaded['process'] != owner or checked['process'] != owner or checked['status'] != 'enumerated'
            or checked['paths_truncated'] or Path(loaded['expected_path']) != addon
            or loaded['matching_paths'] != [str(addon)] or loaded['modules'].count(str(addon)) != 1
            or loaded['expected_sha256'].lower() != target['addon_sha256'].lower()
            or loaded['actual_sha256'].lower() != target['addon_sha256'].lower()):
        raise RuntimeError('Unverified Witcher smoke scene or loaded module')
    modules = {}
    for entry in checked['modules']:
        path = Path(entry['path'])
        name = path.name.lower()
        if (path == exe or name.endswith('.addon64') or name.startswith('sl.')
                or name in ('dxgi.dll', 'nexus-temporal.dll', 'gameoverlayrenderer64.dll', 'nvngx_dlssg.dll')):
            if entry['hash_status'] != 'hashed' or not re.fullmatch('[a-fA-F0-9]{64}', entry['disk_sha256']):
                raise RuntimeError('Unverified Witcher module hash')
            modules.setdefault(name, []).append(entry['disk_sha256'].lower())
    build, = modules.pop(exe.name.lower())
    if modules.get(addon.name.lower()) != [target['addon_sha256'].lower()]:
        raise RuntimeError('Witcher candidate differs from the module inventory')
    conditions = dict(upscaler=probe['enabled'], graphics_aa_mode=probe['graphics_aa_mode'],
                      debugger_sha256=target['debugger_cli_sha256'])
    return (dict(path=str(addon), pid=owner['pid'], sha256=loaded['actual_sha256']),
            dict(scene='smoke', build=build, modules={k: sorted(v) for k, v in modules.items()}, witcher=conditions))


def baseline(out, target, owner, state):
    if target['game'] == 'witcher3':
        loaded, scene = witcher_baseline(out, target, owner)
    else:
        loaded = read(out / 'loaded-module.json')
        scene = dict(scene=target['steam_scene'], build=target.get('steam_build_id'), modules=target['module_sha256'])
    module = Path(loaded['path']).resolve(strict=True)
    if (loaded['pid'] != owner['pid'] or module.name.lower() != target['required_module'].lower()
            or module not in {Path(p) for p in desktop.modules(owner)}
            or runner.sha(module) != loaded['sha256'].lower() or loaded['sha256'].lower() != target['addon_sha256'].lower()):
        raise RuntimeError('Loaded candidate does not match the protected target')
    x, y, right, bottom = desktop.client_screen_rect(owner)
    return dict(game=target['game'], **scene,
                save=target.get('save_sha256'), client=[right - x, bottom - y], addon=loaded['sha256'].lower(),
                gpu=runtime_identity(target, owner),
                settings=state['settings'], resolution=state['identity']['resolution_hash'])


def valid_unified_controls(controls):
    return (isinstance(controls, dict) and type(controls.get('NRSceneFeed')) is bool
            and type(controls.get('NRUnifiedDLSSSR')) is bool and type(controls.get('NRDLSSSRMode')) is int
            and 0 <= controls['NRDLSSSRMode'] <= 7)


def with_requested(facts, samples):
    # Legacy read replies have no requested block. Keep their original baseline intact.
    reads = [sample[side] for sample in samples for side in ('before', 'after')]
    if (any('comparison' in feed or (isinstance(feed.get('requested'), dict)
                                    and 'NRSceneFeed' in feed['requested']) for feed in reads)
            or 'comparison' in facts or 'NRSceneFeed' in facts['settings']):
        source = reads[0].get('comparison') if reads else None
        if (source not in ('auto', 'estimated', 'native') or facts.get('comparison', source) != source
                or any(feed.get('comparison') != source for feed in reads)):
            raise RuntimeError('Scene Feed comparison changed or unavailable during measurement')
        if not valid_unified_controls(reads[0].get('requested')):
            raise RuntimeError('Missing or invalid unified Scene Feed controls')
        facts = dict(facts, comparison=source)
    if not any('requested' in feed for feed in reads):
        return facts
    requested = reads[0].get('requested')
    if (not isinstance(requested, dict) or not requested
            or any(json.dumps(feed.get('requested'), sort_keys=True) != json.dumps(requested, sort_keys=True)
                   for feed in reads[1:])):
        raise RuntimeError('Requested Scene Feed settings changed or unavailable during measurement')
    for k, value in requested.items():
        if k in facts['settings'] and json.dumps(facts['settings'][k]) != json.dumps(value):
            raise RuntimeError(f'Conflicting {k} in measurement baseline')
    return dict(facts, requested=requested, settings=facts['settings'] | requested)


def preset_evidence(reply):
    """Keep only SR controls and scalar reports. NVAPI covers the process, NGX the active feature."""
    if reply.get('ok') is not True:
        return dict(available=False, source='unknown', reported_preset=None)

    def fields(section, names):
        return {k: section[k] for k in names.split() if type(section.get(k)) in (bool, int, float)}

    raw = reply.get('sr', {})
    sr = fields(raw, 'token active pending game_mode render_confirmed create_preset create_quality ngx_preset '
                     'ngx_preset_override render_width render_height output_width output_height evaluations successes')
    sr['requested'] = fields(raw.get('requested', {}), 'enabled preset')
    for key, choices in [('source', ('DLSS', 'Scene Feed', 'FSR', 'XeSS')), ('api', ('DX11', 'DX12', 'Vulkan'))]:
        sr[key] = raw.get(key) if raw.get(key) in choices else 'unknown'
    settings = fields(reply.get('settings', {}), 'NRUnifiedDLSSSR NRSceneFeed NRDLSSSRMode NRSceneTAA '
                      'NRDLSSSRPreset NRDLSSSRQuality '
                      'NRDLSSSRUnifiedRatio NRDLSSSRGlobalRatio NRDLSSSRRatioPerformance NRDLSSSRRatioBalanced '
                      'NRDLSSSRRatioQuality NRDLSSSRRatioUltraPerformance NRDLSSSRRatioUltraQuality '
                      'NRDLSSSRRatioNativeAA NRDLSSSRRatioUltraQualityPlus')
    driver = fields(reply.get('driver', {}), 'available evaluated failed ambiguous dll_loaded dll_selected '
                    'preset_overridden quality_overridden ratio_overridden dlaa_overridden preset quality ratio '
                    'reported_preset reported_mode reported_ratio sr_mask rr_mask result')
    # NVAPI can retain an applied override while the evaluation bit is clear.
    confirmed = (driver.get('available') is True and driver.get('failed') is False
                 and driver.get('ambiguous') is False)
    ngx = sr.get('ngx_preset')
    nvapi = driver.get('preset')
    has_ngx = sr.get('active') is True and type(ngx) is int and 1 <= ngx <= 15
    has_driver = (confirmed and type(nvapi) is int and 1 <= nvapi <= 15
                  and (driver.get('evaluated') is True or driver.get('preset_overridden') is True))
    if has_ngx and has_driver:
        source = 'ngx_and_driver' if ngx == nvapi else 'conflict'
    else:
        source = 'ngx' if has_ngx else 'driver' if has_driver else 'unknown'
    reported = None if source == 'conflict' else ngx if has_ngx else nvapi if has_driver else None
    return dict(available=bool(sr['requested'] or driver or 'active' in sr), settings=settings, sr=sr, driver=driver,
                source=source, reported_preset=reported, preset_name=chr(64 + reported) if reported else None,
                ngx_override=sr.get('ngx_preset_override') if has_ngx else None,
                driver_override=driver.get('preset_overridden') if confirmed and (
                    driver.get('evaluated') is True or driver.get('preset_overridden') is True) else None)


def preset_window(sample):
    # A token is a process-local creation counter. Never compare it across separate runs.
    result = {side: sample.get(side + '_dlss', dict(available=False, source='unknown', reported_preset=None))
              for side in ('before', 'after')}
    a, b = result['before'], result['after']
    first, last = a.get('sr', {}), b.get('sr', {})
    token = first.get('token')
    stable = (type(token) is int and token > 0 and token == last.get('token')
              and first.get('source') == last.get('source') == 'Scene Feed'
              and first.get('api') == last.get('api') and first.get('api') in ('DX11', 'DX12')
              and all(s.get('active') is True and s.get('pending') is False for s in (first, last)))
    sources = (a['source'], b['source'])
    conflict = ('conflict' in sources or (a['reported_preset'] and b['reported_preset']
                                         and a['reported_preset'] != b['reported_preset']))
    ngx = stable and not conflict and all(s in ('ngx', 'ngx_and_driver') for s in sources)
    result.update(stable_scene_feature=stable, conflict=bool(conflict),
                  scene_ngx_preset=a['reported_preset'] if ngx else None)
    return result


@contextmanager
def camera_controller(review, owner, target, meta):
    if not any(s.startswith('pan-') for s in meta['plan']['samples']):
        yield None
        return
    helper = Path(target['controller_path'])
    if runner.sha(helper) != virtual_controller.VERIFIED_SHA256:
        raise RuntimeError('Expected the qualified XInput camera helper')
    # Menu navigation has already removed its controller. Keep the new
    # session's neutral and removal evidence separate from those button events.
    folder = review / 'camera-pad'
    folder.mkdir()
    pad = virtual_controller.BoundController(owner, helper, folder)
    try:
        pad.attach()
        meta['camera_pad'] = dict(helper_sha256=virtual_controller.VERIFIED_SHA256, slot=pad.slot)
        yield pad
    finally:
        pad.close()
        if 'camera_pad' in meta:
            meta['camera_pad']['removed'] = pad.removed


def trace_limit_mib(samples):
    # Eight alternating segments used 247 MiB. A 24-segment run filled
    # 512 MiB before stop. Allow headroom for the longer static samples.
    return max(512, 64 * len(samples))


def measure(out, owner, target, meta, client, check, stop):
    """Called only by the protected read plan. No configuration changes or live PresentMon process."""
    if meta['plan']['mode'] != 'read' or meta['plan']['options'].get('measure') is not True:
        raise ValueError('Measurement requires an explicit read plan')
    runner.output_lifecycle.require_open_game_capture(out)
    review = out / runner.output_lifecycle.CAPTURE_REVIEW
    hz = meta['qpc_frequency']

    def wait(seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            check()
            time.sleep(min(.1, max(0, end - time.monotonic())))

    def snapshot(read, busy):
        deadline = min(stop, time.monotonic() + client.timeout)
        result = read(deadline)
        attempts = 1
        while attempts < 3 and busy(result):
            time.sleep(.02)
            check()
            if time.monotonic() >= deadline:
                break
            result = read(deadline)
            attempts += 1
        return result, attempts

    def boundary(sample, side):
        check()
        start = vfg.clock()
        # A busy render lock leaves the stage telemetry null. Retain one whole
        # response outside the measured interval, never fields from two reads.
        result, reads = snapshot(lambda end: client.scene_feed('read', deadline=end),
                                 lambda reply: reply['ok'] and reply['scene_feed'].get('nr_stages', {}) is None)
        sample[side] = result.get('scene_feed', {})
        if not result['ok'] or not isinstance(sample[side].get('outputs'), list):
            raise RuntimeError('Scene Feed boundary read failed')
        check()
        live = client.status(deadline=min(stop, time.monotonic() + client.timeout))
        state = live['state']
        if (not live['ok'] or state.get('available') is False or state['settings'] != facts['settings']
                or state['identity']['resolution_hash'] != facts['resolution']):
            raise RuntimeError('Measurement settings changed or unavailable')
        check()
        marker_start = vfg.clock()
        reply, _ = snapshot(lambda end: client.sr_output_marker('status', deadline=end),
                            lambda response: response.get('reason') == 'runtime_busy')
        sample[side + '_dlss'] = dict(begin_qpc=marker_start, end_qpc=vfg.clock(), **preset_evidence(reply))
        check()
        # The game's SR input may be linear HDR even when the final display
        # is SDR. Keep the display transform separate from the SR instance.
        marker_start = vfg.clock()
        reply = client.sr_output_marker('hdr_status', deadline=min(stop, time.monotonic() + client.timeout))
        sample[side + '_hdr'] = dict(begin_qpc=marker_start, end_qpc=vfg.clock(),
                                    reason=reply.get('reason'), output=reply.get('hdr') if reply.get('ok') else None)
        check()
        shot = review / f"{sample['name']}-{side}.png"
        begin = vfg.clock()
        stats = desktop.capture(owner, shot, activate=False)
        end = vfg.clock()
        if [stats['width'], stats['height']] != facts['client']:
            raise RuntimeError('Measurement client size changed')
        sample[side + '_evidence'] = dict(read_qpc=start, scene_reads=reads,
                                         nr_stages_available=isinstance(sample[side].get('nr_stages'), dict),
                                         screenshot_begin=begin, screenshot_end=end,
                                         file=shot.name, sha256=runner.sha(shot), stats=stats,
                                         counters={k: state.get(k) for k in ('presents', 'successful_source_frames',
                                                  'nvidia_vfg', 'streamline', 'output_framerate')})

    wait(10)
    check()
    facts = meta['baseline'] = baseline(out, target, owner, meta['initial_state'])
    session = dict(frequency=hz, **(facts['gpu'] or {}))
    # Use only the adapter reader here. CPU accounting is separate from the optional NVML sampler.
    sampler = bridge_telemetry.Sampler(owner, owner, session, None, vfg.clock, lambda _pid: None)
    cpu_edges = []

    def sample_cpu():
        # GetProcessTimes does not depend on the adapter. Keep the same endpoints for all GPUs.
        if os.getenv('NR_NEXUS_BRIDGE_TELEMETRY') == '0':
            return
        before = vfg.clock()
        value = bridge_telemetry.cpu_sample((owner,), desktop.process_metrics)
        if value:
            cpu_edges.append(((before + vfg.clock()) // 2, value))

    etl = out / 'vfg-display.etl'
    saved = review / etl.name
    if etl.exists() or saved.exists() or (out / 'vfg-trace-intent.json').exists():
        raise FileExistsError('Measurement trace already exists')
    trace = None
    sampler.prepare()
    try:
        with (camera_controller(review, owner, target, meta) as pad,
              vfg.trace(out, owner, trace_limit_mib(meta['plan']['samples']), providers_text=PROVIDERS) as trace):
            check()
            start = vfg.clock()
            sampler.begin(start, start + int((stop - time.monotonic()) * hz))
            for i, motion in enumerate(meta['plan']['samples'], 1):
                sample = dict(name=f'{i:02}-{motion}', inputs=[], complete=False)
                meta['samples'].append(sample)
                boundary(sample, 'before')
                position = meta['plan']['options'].get('layer_pixels')
                if position is None:
                    wait(.8)
                else:
                    # Keep both the GPU copy and the pipe command out of the
                    # timed interval. No HUD-less tag is a valid observation.
                    probe = sample['layer_pixels'] = dict(position=position, request_qpc=vfg.clock())
                    try:
                        armed = client.scene_feed('layer_pixels', layer_pixels=position,
                                                  deadline=min(stop, time.monotonic() + client.timeout))
                        if not armed['ok']:
                            raise RuntimeError('Layer sample request rejected')
                        probe['armed_qpc'] = vfg.clock()
                        wait(.8)
                    finally:
                        if not client.scene_feed('layer_cancel', deadline=min(stop, time.monotonic() + client.timeout))['ok']:
                            raise RuntimeError('Layer sample cancellation rejected')
                    probe['cancelled_qpc'] = vfg.clock()
                check()
                sample['start'] = vfg.clock()
                sample_cpu()
                if motion == 'turn':
                    sample['inputs'] = vfg.movement(owner, check)
                elif motion.startswith('pan-'):
                    check()
                    begin = vfg.clock()
                    event = pad.pan(motion.removeprefix('pan-'))
                    sample['inputs'].append(dict(begin_qpc=begin, end_qpc=vfg.clock(), **event))
                    wait(.3)
                else:
                    wait(10)
                sample_cpu()
                sample['end'] = vfg.clock()
                boundary(sample, 'after')
                sample['complete'] = True
            check()
    finally:
        sampler.close()
        # Keep the original intent and closure proof at the runner root for its independent stop check.
        if trace and trace.get('stopped') and trace.get('etl_sha256') and etl.is_file():
            etl.rename(saved)
            meta['trace'] = dict(file=saved.name, sha256=trace['etl_sha256'], session=trace['session'])
    if 'trace' not in meta:
        raise RuntimeError('Missing closed measurement ETL')
    meta['board'] = dict(scope='whole_adapter_nvml', status=sampler.gpu_status if sampler.enabled else 'unavailable',
                         samples=sampler.gpu.copy())
    meta['cpu'] = cpu_edges
    check()
    final = baseline(out, target, owner, meta['initial_state'])
    if target.get('game') == 'witcher3' and (not facts['gpu'] or not final['gpu']):
        # Inconclusive adapter evidence discards only the optional whole-board telemetry.
        facts['gpu'] = final['gpu'] = None
        meta['board'].update(status='unavailable', samples=[])
    if facts != final:
        raise RuntimeError('Loaded module, client or active GPU changed')
    meta['baseline'] = with_requested(facts, meta['samples'])


def period(wire, timeline, owner, sample, board, cpu):
    start, end, hz = sample['start'], sample['end'], wire['hz']
    if not 0 < start < end or wire['pid'] != owner['pid'] or wire['reason']:
        raise ValueError('Invalid measurement window, owner or collector status')
    rows = [p for p in wire['packets'] if start <= p.start < end]
    chains = {p.chain for p in rows if p.hwnd == owner['hwnd'] and p.chain and p.outcome == 'S' and p.displays}
    result = dict(name=sample['name'], start=start, end=end, seconds=(end - start) / hz,
                  gpu_busy_ms=None, gpu_busy_status='unavailable', gpu_status=board['status'],
                  board={k: bridge_telemetry.aggregate(board['samples'], k, start, end, hz)
                         for k in bridge_telemetry.GPU_FIELDS} if board['status'] == 'matched' else None,
                  cpu_percent_one_logical=bridge_telemetry.aggregate(cpu, 'source', start, end, hz, cpu=True),
                  sdk_status='unavailable', display_status='unavailable')
    result['dlss'] = preset_window(sample)
    result['hdr'] = {side: sample.get(side + '_hdr') for side in ('before', 'after')}
    result['power_status'] = ('whole_adapter_nvml' if (result['board'] or {}).get('power_w') else 'unavailable')
    if len(chains) != 1:
        return dict(result, reason='ambiguous_output_chain' if chains else 'no_matching_window')
    chain = chains.pop()
    packets = [p for p in rows if p.chain == chain]
    if any(p.hwnd != owner['hwnd'] for p in packets) or any(a.start >= b.start for a, b in zip(packets, packets[1:])):
        return dict(result, reason='conflicting_window_or_present_order')
    selected, planes, stamps = [(chain, end - 1, [])], set(), []
    for packet in packets:
        if packet.outcome != 'S' or not packet.displays:
            if packet.outcome != 'D' or packet.displays:
                selected.append((chain, end - 1, []))
            continue
        for event in packet.displays:
            if event.stamp >= end:
                continue
            if event.stamp < packet.start:
                return dict(result, reason='inverted_display_time')
            if event.plane != (-1, -1):
                planes.add(event.plane)
            selected[-1][2].append((event, packet.start))
            stamps.append([packet.start, event.stamp, 'H' if event.hardware else 'O', event.role, event.present_id,
                           event.os_stamp, event.token, event.phase, event.count])
    if not stamps or len(planes) > 1 or (-2, -2) in planes:
        return dict(result, reason='missing_or_ambiguous_display_plane')
    domains = bridge_metrics._domains(selected, hz)
    # Never splice whole refresh timestamps and OS endpoints into one display clock.
    check, content, bases = bridge_metrics._common_clock(selected, not domains['os_only']['receipts'], hz)
    result['clock_check'] = check
    if check['basis'] == 'hardware' and domains['hardware']['nonrepeat']['reason'] == 'invalid_hardware_present_id':
        check['issues']['invalid_hardware_present_id'] = 1
    if not check['issues']:
        result['content_cadence'] = bridge_metrics._cadence(content, hz)
        result['base_cadence'] = bridge_metrics._cadence(bases, hz)
    result.update(chain=chain, display_status='observed', domains=domains,
                  present_outcomes=dict(Counter(p.outcome for p in packets)), display_stamps=stamps)
    runs = [r for r in timeline['sdk_runs'] if r['pid'] == owner['pid'] and r['physical_swapchain'] == chain
            and start <= r['run_begin_qpc'] <= r['run_end_qpc'] < end]
    result['sdk_runs'] = [{k: r[k] for k in ('run_begin_qpc', 'run_end_qpc', 'source_sequence', 'phase',
                                             'sdk_result', 'model_generation')} for r in runs]
    if runs:
        result['sdk_status'] = 'standalone_vfg_observed'
    result['vfg_dxgi'] = [{k: r[k] for k in ('dxgi_begin_qpc', 'dxgi_end_qpc', 'dxgi_acceptance', 'phase',
                                              'source_sequence', 'output_generation')}
                          for r in timeline['attempts'] if r['pid'] == owner['pid'] and r['physical_swapchain'] == chain
                          and r.get('dxgi_begin_qpc') and r.get('dxgi_end_qpc')
                          and start <= r['dxgi_begin_qpc'] <= r['dxgi_end_qpc'] < end]
    return result


def decode(etl, receipt, monitor, reader):
    import fg_timing
    sys.path.insert(0, str(ROOT / 'tools'))
    from project_temp import project_temporary_directory
    pid = receipt['pid']
    report = fg_timing.analyze_vfg_etl(etl, pid, None, receipt, etl_reader=reader)
    trace = report['trace']
    if not trace['valid'] or trace['session'] != receipt['session']:
        raise RuntimeError('ETL loss or session mismatch')
    with project_temporary_directory() as scratch:
        path = Path(scratch) / 'scene-feed.npm1'
        with path.open('xb') as stream:
            subprocess.run([str(monitor), '--etl', str(etl), '--pid', str(pid)], cwd=scratch,
                           env=dict(os.environ, TEMP=scratch, TMP=scratch, TMPDIR=scratch),
                           stdout=stream, stdin=subprocess.DEVNULL, timeout=60, check=True,
                           creationflags=subprocess.CREATE_NO_WINDOW)
        wire = bridge_metrics.read_wire(path)
    if (wire['reason'] or wire['pid'] != pid or wire['hz'] != receipt['qpc_frequency']
            or runner.sha(etl) != trace['sha256']):
        raise RuntimeError('PresentMon data incomplete or not from the same ETL')
    return wire, report['vfg_timeline'], trace


def re4_conditions(out, baseline):
    # Every isolated fixture has a fresh absolute root. Compare the same
    # relative DLL names and hashes without masking any other module changes.
    target = read(out / 'target.json')
    if target.get('external_addon_path'):
        stage = Path(target['external_addon_path']).parent
        baseline['modules'] = {
            Path(key).relative_to(stage).as_posix() if Path(key).is_relative_to(stage) else key: value
            for key, value in baseline['modules'].items()}
    baseline['checkpoint'] = target.get('reference_sha256')
    deployment = out.parents[1]
    if (deployment / 'preflight.json').is_file():
        pre = read(deployment / 'preflight.json')
        verified = read(deployment / 'verified.json')
        if (Path(pre['run']) != out or Path(verified['game']) != out or verified['seal'] != pre['seal']
                or not verified['restored']):
            raise ValueError('Mismatched RE4 deployment or restoration')
        config = Path(target['executable']).with_name('local_config.ini')
        baseline['re4'] = dict(fsr2=pre['fsr2'], window=pre['window_mode'], config=pre['staged'].get(str(config)),
                               isolated=sorted(Path(p).name for p in pre['disabled']))


def verified_capture(run, option):
    out = run.resolve(strict=True)
    if out.drive.upper() != 'D:' or not out.is_relative_to(ROOT / 'tmp'):
        raise ValueError('Expected a protected D: project tmp run')
    owner, guard, lifecycle, trace, data = (read(out / file) for file in (
        'owned-process.json', 'guard-complete.json', 'artifact-lifecycle.json', 'vfg-capture-receipt.json',
        'scene-feed.json'))
    checks = lifecycle['captureCleanupChecks']
    if (not data['complete'] or not trace['stopped'] or not guard['verified']
            or not guard['owned_process_exited'] or not guard['collectors_stopped']
            or lifecycle['status'] != 'Passed' or data['plan']['options'].get(option) is not True
            or not all(checks.get(k) is True for k in ('gameExited', 'collectorsStopped', 'originalsRestored'))
            or not runner.capture_complete(out, owner['pid']) or not runner.capture_script_complete(out, owner['pid'])
            or any(owner[k] != trace[k] or owner[k] != data['identity'][k] for k in ('pid', 'created', 'hwnd', 'path'))
            or data['trace']['session'] != trace['session'] or data['trace']['sha256'] != trace['etl_sha256']
            or data['qpc_frequency'] != trace['qpc_frequency']):
        raise RuntimeError('Unverified Scene Feed run, process, trace or recovery')
    etl = out / runner.output_lifecycle.CAPTURE_REVIEW / 'vfg-display.etl'
    if etl.resolve(strict=True) != etl:
        raise ValueError('Expected the original review ETL')
    return out, owner, trace, data, etl


def reduce(run):
    out, owner, trace, data, etl = verified_capture(run, 'measure')
    if data.get('game') == 're4-dx12':
        re4_conditions(out, data['baseline'])
    if data.get('game') == 'witcher3' or read(out / 'target.json').get('game') == 'witcher3':
        from scene_feed_comparison import witcher_capture
        sealed, _ = witcher_capture(out.parents[1], measurement=True)
        if sealed != data or data['baseline']['witcher']['upscaler'] != data['game_upscaler']:
            raise RuntimeError('Witcher measurement belongs to another capture')
        receipt = read(out.parents[1] / 'receipt.json')
        data['baseline']['witcher'].update(ini_sha256=receipt['test_game_config_sha256'].lower(),
                                           settings=receipt['sr_test']['readback']['game_settings'])
    monitor = ROOT / 'build/dev-control/Release/NR-Nexus/monitor/nexus-presentmon.exe'
    reader = ROOT / '.local/game-test/read-vfg-etl.exe'
    wire, timeline, evidence = decode(etl, trace, monitor, reader)
    periods = []
    last = trace['start_qpc']
    for sample in data['samples']:
        if not sample['complete'] or not last <= sample['start'] < sample['end'] <= trace['end_qpc']:
            raise ValueError('Overlapping or incomplete measurement')
        last = sample['end']
        periods.append(period(wire, timeline, owner, sample, data['board'], data['cpu']))
    result = dict(schema='scene-feed-performance/1', baseline=with_requested(data['baseline'], data['samples']),
                  plan=data['plan'],
                  script_sha256=data['script_sha256'], providers_sha256=trace['providers_sha256'],
                  display_stamp_fields=['present_qpc', 'display_qpc', 'clock', 'role', 'present_id', 'os_qpc',
                                        'token', 'phase', 'count'],
                  monitor_sha256=runner.sha(monitor), trace=evidence, periods=periods)
    runner.dump(out / 'scene-feed-performance.json', result)
    return result


def compare(first, second, varied):
    # Compare stable inputs, not the capture PID, absolute deployment paths or the per-run ETL hash.
    conditions = ('game', 'scene', 'build', 'save', 'client', 'addon', 'modules', 'gpu', 'resolution', 'comparison', 'witcher',
                  'checkpoint', 're4')
    dimensions = {key: [first['baseline'].get(key), second['baseline'].get(key)] for key in conditions}
    for key in ('script_sha256', 'providers_sha256', 'monitor_sha256', 'plan'):
        dimensions[key] = [first[key], second[key]]
    presets = []
    for report in (first, second):
        edges = [p.get('dlss', {}).get(side, {}) for p in report.get('periods', []) for side in ('before', 'after')]
        presets.append([dict(source=edge.get('source', 'unknown'), reported=edge.get('reported_preset'),
                             requested=edge.get('settings', {}).get('NRDLSSSRPreset'),
                             created=edge.get('sr', {}).get('create_preset'), active=edge.get('sr', {}).get('active'),
                             ngx_override=edge.get('ngx_override'), driver_override=edge.get('driver_override'))
                        for edge in edges])
    if any(a['active'] and b['active'] and a != b for a, b in zip(*presets)):
        dimensions['dlss_presets'] = presets
    differences = {key: pair for key, pair in dimensions.items() if pair[0] != pair[1]}
    a, b = first['baseline']['settings'], second['baseline']['settings']
    changed = {k: [a.get(k), b.get(k)] for k in sorted(a.keys() | b.keys())
               if k not in a or k not in b or json.dumps(a[k], sort_keys=True) != json.dumps(b[k], sort_keys=True)}
    unknown = [key for key in ('gpu', 'addon', 'client', 'build') if not all(dimensions[key])]
    if any(('NRSceneFeed' in base['settings'] or 'comparison' in base)
           and (not valid_unified_controls(base['settings']) or base.get('comparison') not in ('auto', 'estimated', 'native'))
           for base in (first['baseline'], second['baseline'])):
        unknown.append('scene_feed_controls')
    if any(edge['source'] == 'conflict' or (edge['active'] is not False and edge['source'] == 'unknown')
           for edges in presets for edge in edges) or any(
               p.get('dlss', {}).get('before', {}).get('sr', {}).get('active') and not p['dlss'].get('scene_ngx_preset')
               for report in (first, second) for p in report.get('periods', [])):
        unknown.append('dlss_presets')
    return dict(varied=varied, changed_settings=changed, other_conditions=differences,
                unknown=unknown, dlss_presets=presets, game_ini_scope='verify_screen_percentage_separately',
                matched_recorded_conditions=not differences and not unknown and set(changed) == set(varied))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Reduce a stopped Scene Feed --measure run offline')
    parser.add_argument('run', type=Path)
    parser.add_argument('--compare-with', type=Path, help='Compare two existing summaries without reading ETLs')
    parser.add_argument('--vary', action='append', choices=('NRSceneFeed', 'NRUnifiedDLSSSR', 'NRDLSSSRMode',
                                                          'NRIndependentFG', 'NRSceneTAA', 'NRNativeDlaa',
                                                          'NRSceneMotionPolicy'), default=[])
    args = parser.parse_args()
    if args.compare_with:
        pair = [read(p / 'scene-feed-performance.json') for p in (args.run, args.compare_with)]
        print(json.dumps(compare(*pair, args.vary), indent=2))
    else:
        if args.vary:
            parser.error('--vary requires --compare-with')
        for item in reduce(args.run)['periods']:
            print(item['name'], item['display_status'], item['sdk_status'], item['power_status'])
