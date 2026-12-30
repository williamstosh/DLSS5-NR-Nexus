"""Prepare a Scene Feed plan or collect it inside the protected Steam runner."""
import argparse
from contextlib import ExitStack, contextmanager, nullcontext
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import time

import camera_sweep
import desktop
import runner
from static_capture import ROOT, context, development_client, integer, read
from vfg_capture import clock

CAPTURE_DRIVE = 'D:'
CAPTURE_MODES = ('dx11', 'replay', 'read', 'census')
SAMPLES = ('static', 'turn', 'pan-right', 'pan-left')
TOGGLE_KEYS = {'feed': 'NRSceneFeed', 'sr': 'NRUnifiedDLSSSR', 'motion': 'comparison', 'taa': 'NRSceneFeed',
               'picture-layers': 'NRScenePictureLayers', 'interface-stands': 'NRSceneInterfaceStands'}
SCENE_SETTINGS = ('NRSceneFeed', 'NRUnifiedDLSSSR', 'NRDLSSSRMode', 'NRMotionEstimator', 'NRIndependentFG',
                  'NRFrameGenerationInput', 'NRIndependentFGBackend', 'NRDLSSMFGModel')


def validate_plan(mode, samples, options):
    if mode not in CAPTURE_MODES or not isinstance(samples, list) or not samples:
        raise ValueError('Specify a capture mode and at least one sample')
    if any(sample not in SAMPLES for sample in samples):
        raise ValueError('Unexpected Scene Feed sample')
    if any(s.startswith('pan-') for s in samples) and (mode != 'read' or options.get('measure') is not True):
        raise ValueError('Controller pans require a measured read')
    if mode == 'census':
        if set(options) != {'frames'} or integer(options['frames'], 'frames', 3, 48) % 3:
            raise ValueError('A census takes only frames in groups of three')
    elif mode == 'dx11':
        if (set(options) - {'sparse_guides', 'enable_nr_after_entry'} != {'frames', 'shader', 'crop_width', 'crop_height'}
                or ('sparse_guides' in options and options['sparse_guides'] is not True)
                or type(options.get('enable_nr_after_entry', False)) is not bool):
            raise ValueError('Missing or unexpected D3D11 arm options')
        integer(options['frames'], 'frames', 1, 32)
        integer(options['shader'], 'shader', 0, 0xffffffff)
        width = integer(options['crop_width'], 'crop_width', 0, 16384)
        height = integer(options['crop_height'], 'crop_height', 0, 16384)
        if bool(width) != bool(height):
            raise ValueError('Use two positive crop dimensions or two zeros')
    elif mode in ('replay', 'read'):
        if type(options.get('enable_nr_after_entry', False)) is not bool:
            raise ValueError('enable_nr_after_entry must be Boolean')
        keys = set(options) - {'enable_nr_after_entry'}
        if 'layer_pixels' in keys:
            patch = options['layer_pixels']
            if (mode != 'read' or options.get('measure') is not True or not isinstance(patch, list)
                    or len(patch) != 2 or any(type(v) is not int or not 0 <= v <= 16384 - 64 for v in patch)):
                raise ValueError('Layer pixels require a measured read and a valid 64x64 region')
            keys.remove('layer_pixels')
        if 'warmup_seconds' in keys:
            if mode != 'read':
                raise ValueError('Warm-up is a read observation offset')
            integer(options['warmup_seconds'], 'warmup_seconds', 1, 90)
            keys.remove('warmup_seconds')
        if 'stray_meow_prompt' in keys:
            keys.remove('stray_meow_prompt')
            layer_toggle = keys == {'toggle'} and options['toggle'] in ('picture-layers', 'interface-stands')
            measurement = keys == {'measure', 'sampler_sha256'}
            if mode != 'read' or options['stray_meow_prompt'] is not True or not (layer_toggle or measurement):
                raise ValueError('Stray meow prompt requires a layer toggle or a bounded measurement')
        if 'native_view' in options:
            if (mode != 'read' or set(options) != {'sr_status', 'sampler_sha256', 'native_view'}
                    or options['native_view'] is not True):
                raise ValueError('Native view requires read-only SR status without any other actions')
            keys.remove('native_view')
        if mode == 'replay':
            if keys != {'frames'}:
                raise ValueError('Replay requires frames and takes no other recorder options')
            integer(options['frames'], 'frames', 24, 48)
        elif {'profile_slots', 'confirm_restore'} <= keys:
            if 'slot_images' in options and options['slot_images'] is not True:
                raise ValueError('Expected explicit Profile Slot image review')
            extra = keys - {'profile_slots', 'confirm_restore', 'slot_images'}
            if 'enable_nr_after_entry' in options or (extra and extra != {'sr_status', 'sampler_sha256'}):
                raise ValueError('Only the read-only SR sample can accompany Profile Slot actions')
            if extra and (options['sr_status'] is not True
                          or options['sampler_sha256'] != runner.sha(Path(__file__).with_name('scene_feed_performance.py'))):
                raise ValueError('Invalid SR sample or changed helper. Prepare a new plan')
            actions = options['profile_slots']
            if (not isinstance(actions, list) or not actions
                    or any(not isinstance(a, str) or not re.fullmatch(r'status|switch:[1-6]|restore:[1-3]', a)
                           for a in actions)
                    or options['confirm_restore'] is not any(a.startswith('restore:') for a in actions)):
                raise ValueError('Use status, switch:1..6 or restore:1..3 with explicit --confirm-restore')
        elif keys == {'toggle'}:
            if options['toggle'] not in tuple(TOGGLE_KEYS):
                raise ValueError('Expected one of: ' + ', '.join(TOGGLE_KEYS))
        elif keys:
            if (keys not in ({'measure', 'sampler_sha256'}, {'sr_status', 'sampler_sha256'})
                    or options.get('measure', options.get('sr_status')) is not True):
                raise ValueError('Unexpected read options')
            if options['sampler_sha256'] != runner.sha(Path(__file__).with_name('scene_feed_performance.py')):
                raise ValueError('Scene Feed measurement helper changed. Prepare a new plan')
    return dict(mode=mode, samples=samples, options=options)


def prepare(argv):
    parser = argparse.ArgumentParser(description='Prepare a protected capture. Prints the runner -OutputRoot.')
    parser.add_argument('--output-root', type=Path, required=True)
    parser.add_argument('--mode', choices=CAPTURE_MODES, required=True)
    parser.add_argument('--samples', choices=SAMPLES, nargs='+', default=['static'])
    read_action = parser.add_mutually_exclusive_group()
    read_action.add_argument('--measure', action='store_true', help='Measure protected read stages with one bounded ETL')
    parser.add_argument('--layer-pixels', nargs=2, type=int, metavar=('LEFT', 'TOP'),
                        help='Before each measurement, sample a 64x64 backbuffer and XeFG HUD-less pair in the ETL')
    read_action.add_argument('--sparse-guides', action='store_true',
                             help='Trace a same-raster guide patch from D3D11 decode through normalization and XeFG tags')
    read_action.add_argument('--sr-status', action='store_true', help='Read SR instance counters and driver reports without an ETL')
    parser.add_argument('--native-view', action='store_true',
                        help='Collect bounded native output observations for protected Witcher 3 SR samples with NR off')
    parser.add_argument('--profile-slots', nargs='+', metavar='ACTION',
                        help='Observe status, switch:1..6 or restore:1..3 before each group of read samples')
    parser.add_argument('--slot-images', action='store_true', help='Save one local client image after each isolated Slot sample')
    parser.add_argument('--confirm-restore', action='store_true', help='Confirm isolated official Slot restores')
    read_action.add_argument('--toggle', choices=tuple(TOGGLE_KEYS),
                             help='Change and restore one scene setting, unified SR or the DEV motion comparison')
    parser.add_argument('--frames', type=int)
    parser.add_argument('--warmup-seconds', type=int, help='Delay read sampling during scene loading; no gameplay claim')
    parser.add_argument('--enable-nr-after-entry', action='store_true')
    parser.add_argument('--stray-meow-prompt', action='store_true',
                        help='Use the confirmed Stray Slot 2 W route before a layer toggle or a bounded measurement')
    parser.add_argument('--shader', type=lambda value: int(value, 0))
    parser.add_argument('--crop-width', type=int)
    parser.add_argument('--crop-height', type=int)
    args = parser.parse_args(argv)
    options = {key: value for key, value in vars(args).items()
               if key in ('frames', 'shader', 'crop_width', 'crop_height', 'warmup_seconds') and value is not None}
    if args.layer_pixels is not None:
        if not args.measure:
            parser.error('--layer-pixels requires --measure')
        options['layer_pixels'] = args.layer_pixels
    if args.sparse_guides:
        if args.mode != 'dx11':
            parser.error('--sparse-guides requires --mode dx11')
        options['sparse_guides'] = True
    if args.measure or args.sr_status:
        if args.mode != 'read':
            parser.error('SR status and measurement require --mode read')
        options['measure' if args.measure else 'sr_status'] = True
        options['sampler_sha256'] = runner.sha(Path(__file__).with_name('scene_feed_performance.py'))
    if args.native_view:
        if not args.sr_status or args.profile_slots or args.confirm_restore or args.enable_nr_after_entry:
            parser.error('--native-view requires --mode read --sr-status without setting changes')
        options['native_view'] = True
    if args.profile_slots or args.confirm_restore or args.slot_images:
        if not args.profile_slots or args.mode != 'read' or args.enable_nr_after_entry or args.toggle or args.measure:
            parser.error('Profile actions require --mode read --profile-slots and accept only optional --sr-status')
        options.update(profile_slots=args.profile_slots, confirm_restore=args.confirm_restore)
        if args.slot_images:
            options['slot_images'] = True
    if args.toggle:
        if args.mode != 'read':
            parser.error('--toggle requires --mode read')
        options['toggle'] = 'feed' if args.toggle == 'taa' else args.toggle
    if args.stray_meow_prompt:
        options['stray_meow_prompt'] = True
    if args.enable_nr_after_entry:
        if args.mode not in ('dx11', 'replay', 'read'):
            parser.error('--enable-nr-after-entry requires --mode dx11, replay or read')
        options['enable_nr_after_entry'] = True
    if args.mode == 'dx11':
        options.setdefault('frames', 8)
        options.setdefault('shader', 0)
        if 'crop_width' not in options and 'crop_height' not in options:
            options.update(crop_width=1280, crop_height=720)
    elif args.mode == 'replay':
        options.setdefault('frames', 24)
    elif args.mode == 'census':
        options.setdefault('frames', 3)
    plan = validate_plan(args.mode, args.samples, options)
    base = Path(os.path.abspath(args.output_root))
    if base.drive.upper() != CAPTURE_DRIVE or not base.is_relative_to(ROOT / 'tmp'):
        raise ValueError('Use the project tmp directory on D:')
    # The normal-user relaunch preserves runner arguments, not caller environment variables.
    data = json.dumps(plan, sort_keys=True, indent=2).encode('utf-8')
    output = runner.local_output_root(base / ('plan-' + hashlib.sha256(data).hexdigest()[:16]))
    path = output / 'scene-feed-plan.json'
    if not path.exists():
        with path.open('xb') as stream:
            stream.write(data)
    if path.resolve() != path or path.read_bytes() != data:
        raise ValueError('The existing Scene Feed plan changed')
    return output


def load_plan(run, game, *, steam_scene=None):
    folder = run.parent
    # The Witcher acceptance wrapper always creates these two directories under -OutputRoot.
    witcher_run = (game == 'witcher3' and folder.name == 'game-runs'
                   and re.fullmatch(r'acceptance-\d{8}T\d{6}Z', folder.parent.name))
    if witcher_run:
        folder = folder.parent.parent
    path = folder / 'scene-feed-plan.json'
    if run.drive.upper() != CAPTURE_DRIVE or not run.is_relative_to(ROOT / 'tmp') or path.resolve(strict=True) != path:
        raise ValueError('Expected the original Scene Feed plan below project tmp/')
    data = path.read_bytes()
    if folder.name != 'plan-' + hashlib.sha256(data).hexdigest()[:16]:
        raise ValueError('Expected the original Scene Feed plan for this run')
    plan = validate_plan(**json.loads(data))
    if any(s.startswith('pan-') for s in plan['samples']) and (game != 're4-dx12' or steam_scene != 'checkpoint'):
        raise ValueError('Controller pans require the protected RE4 checkpoint')
    if plan['options'].get('stray_meow_prompt') and (game != 'stray' or steam_scene != 'inside-wall-slot-2'):
        raise ValueError('Stray meow prompt requires the protected inside-wall-slot-2 scene')
    if game == 'the-forest' and steam_scene == 'window':
        # No confirmed in-game save or navigation yet. Passive observations
        # can run on the owned window, without a synthetic camera input.
        if set(plan['samples']) == {'static'} and (plan['mode'] == 'census'
                or (plan['mode'] == 'read' and set(plan['options']) - {'warmup_seconds'} == {'sr_status', 'sampler_sha256'})):
            return plan
        raise ValueError('The Forest window supports passive SR status or static census samples')
    if plan['mode'] == 'census':
        if (game in ('stray', 'bridge-curse-dx11', 'bridge-curse-dx12', 'witcher3')
                or (game == 're4-dx12' and steam_scene == 'checkpoint')):
            return plan
        raise ValueError('Expected a protected D3D11 or D3D12 gameplay scene for a census')
    if plan['options'].get('native_view') and not witcher_run:
        raise ValueError('Native view requires a protected Witcher 3 acceptance run')
    read_keys = plan['options'].keys() - {'layer_pixels'}
    if witcher_run and plan['mode'] == 'read' and read_keys == {'measure', 'sampler_sha256'}:
        return plan
    if (game == 'witcher3' and plan['mode'] == 'read' and plan['options'].get('sr_status')
            and 'profile_slots' not in plan['options']):
        return plan
    if game == 're4-dx12' and plan['mode'] == 'read':
        if set(plan['samples']) == {'static'} and set(plan['options']) == {'sr_status', 'sampler_sha256'}:
            return plan
        if steam_scene == 'checkpoint' and read_keys in (
                {'measure', 'sampler_sha256'}, {'sr_status', 'sampler_sha256'}, {'toggle'}):
            return plan
    if game == 'bg3-vulkan' and plan['mode'] == 'read' and set(plan['samples']) == {'static'}:
        options = plan['options']
        if (options.get('sr_status') and set(options) == {'sr_status', 'sampler_sha256', 'profile_slots', 'confirm_restore'}
                and options['profile_slots'] in (['status'], ['status', 'switch:1'])):
            return plan
    if (game not in ('stray', 'bridge-curse-dx11', 'bridge-curse-dx12')
            or (plan['mode'] != 'read' and (game == 'bridge-curse-dx12') != (plan['mode'] == 'replay'))):
        raise ValueError('Unexpected target game or graphics API for this plan')
    return plan


def require_file(folder, name, size):
    path = folder / name
    if (path.name != name or path.resolve(strict=True) != path or not path.is_file()
            or size <= 0 or path.stat().st_size != size):
        raise RuntimeError(f'Invalid capture payload: {name}')


def verify_dx11(folder, options):
    result = []
    files = sorted(folder.glob('*.json'))
    if len(files) != options['frames']:
        raise RuntimeError('Wrong D3D11 frame count on disk')
    for path in files:
        data = read(path)
        if (data['schema'] != 'scene-feed/1' or data['api'] != 'd3d11' or not data['candidates']
                or path.name != f"{data['frame']}-{data['pass']}.json"
                or (options['shader'] and int(data['shader'], 0) != options['shader'])):
            raise RuntimeError('D3D11 frame does not belong to this capture')
        for plane in data['candidates']:
            require_file(folder, plane['file'], plane['row_pitch'] * plane['height'])
        if data.get('decoded'):
            for key in ('motion_plane', 'coverage_plane'):
                plane = data['decoded'][key]
                require_file(folder, plane['file'], plane['row_pitch'] * plane['height'])
        for buffer in data['constant_buffers']:
            require_file(folder, buffer['file'], buffer['size'])
        result.append(dict(file=path.name, sha256=runner.sha(path),
                           **{k: data[k] for k in ('session', 'stream', 'frame', 'pass', 'shader', 'qpc')}))
        if options.get('sparse_guides') and data.get('decoded'):
            planes = [p for p in data['candidates'] if p['slot'] == 3]
            planes.extend(data['decoded'][key] for key in ('motion_plane', 'coverage_plane'))
            result[-1]['guide_sha256'] = {p['file']: runner.sha(folder / p['file']) for p in planes}
    result.sort(key=lambda row: row['frame'])
    if (len({(row['session'], row['stream']) for row in result}) != 1
            or len({row['frame'] for row in result}) != len(result)):
        raise RuntimeError('Mixed or duplicate D3D11 source frames')
    return result


def verify_replay(folder, count):
    result = []
    for index in range(count):
        prefix = f'frame-{index}'
        path = folder / (prefix + '.meta')
        data = dict(row.split('=', 1) for row in path.read_text(encoding='utf-8').splitlines())
        if (data['schema'] != 'nr-nexus-upscaled-replay-v1' or data['complete'] != '1'
                or int(data['index']) != index or int(data['frames_requested']) != count):
            raise RuntimeError('Invalid D3D12 replay metadata')
        for plane in ('S', 'M', 'D', 'E'):
            if plane == 'E' and data[plane] == 'null':
                continue
            if data[plane] != f'{prefix}.{plane}.raw':
                raise RuntimeError('Unexpected D3D12 replay plane')
            require_file(folder, data[plane], int(data[plane + '.row_bytes']) * int(data[plane + '.height']))
        row = {k: int(data[k]) for k in ('source', 'source_generation', 'output', 'output_epoch',
                                         'sequence', 'source_ns', 'reset')}
        if result and (row['sequence'] != result[-1]['sequence'] + 1 or row['source_ns'] <= result[-1]['source_ns']
                       or any(row[k] != result[-1][k] for k in ('source', 'source_generation', 'output', 'output_epoch'))):
            raise RuntimeError('D3D12 replay source, time or sequence changed')
        result.append(dict(file=path.name, sha256=runner.sha(path), **row))
    return result


def check_replay_settings(settings):
    if (settings.get('NRHookPoint') != 0 or settings.get('NRPasses') != 2
            or settings.get('NRPass2Stage', 0) not in (0, 2)):
        raise RuntimeError('Replay requires two Upscaled passes (NRHookPoint=0, NRPasses=2, '
                           'NRPass2Stage=0 inherited or 2 Upscaled). Observed ' +
                           ', '.join(f'{k}={settings.get(k)}' for k in ('NRHookPoint', 'NRPasses', 'NRPass2Stage')))


def prompt_image(review, name, owner, check, end):
    path = review / (name + '.png')
    check(end)
    if path.exists() or path.is_symlink():
        raise FileExistsError(path)
    begin = clock()
    stats = desktop.capture(owner, path, activate=False)
    captured = clock()
    check(end)
    return dict(file=path.name, begin_qpc=begin, end_qpc=captured, sha256=runner.sha(path),
                prompt_visual_review='pending', **stats)


def stray_meow_route(out, owner, review, check, stop, evidence):
    # The runner has already confirmed this slot, save and owned window.
    scene = read(out / 'scene.json')
    evidence.update(save_sha256=scene['saved_file_sha256'], inputs=[], images=[])
    evidence['images'].append(prompt_image(review, 'meow-entry', owner, check, stop))
    # Previously observed prompt route: three 1.7s forward holds, then 1.9s.
    for index, seconds in enumerate((1.7, 1.7, 1.7, 1.9), 1):
        settle = .28 if index <= 3 else .25
        check(stop - seconds - settle)
        begin = clock()
        desktop.key(owner, 'W', seconds, activate=False)
        evidence['inputs'].append(dict(key='W', seconds=seconds, begin_qpc=begin, end_qpc=clock()))
        time.sleep(settle)
        evidence['images'].append(prompt_image(review, f'meow-walk-{index}', owner, check, stop))


def toggle_read(sample, choice, client, check, stop, turn, image=None):
    key = TOGGLE_KEYS[choice]
    comparison = choice == 'motion'
    limit = stop - 4  # Reserve a separate bounded restore window before any outer NR restoration.

    def deadline(end):
        check(end)
        return min(end, time.monotonic() + client.timeout)

    def snapshot(label, end):
        if label != 'before':
            check(end)
            time.sleep(.45)
        check(end)
        begin, first = clock(), len(sample['inputs'])
        if image:
            # Count only the observation window with this stage's setting already applied.
            initial = client.scene_feed('read', deadline=deadline(end))
            sample[label + '_window_begin'] = dict(qpc=clock(), ok=initial['ok'],
                                                   scene_feed=initial.get('scene_feed'))
        if turn:
            turn(end=end)
        elif image:
            check(end - .5)
            time.sleep(.5)
        start = clock()
        reply = client.scene_feed('read', deadline=deadline(end))
        feed = sample[label] = reply.get('scene_feed', {})
        live = client.status(deadline=deadline(end))
        state = live['state']
        sample[label + '_evidence'] = dict(begin_qpc=begin, first_input=first, input_count=len(sample['inputs']) - first,
                                          read_qpc=start, end_qpc=clock(), counters={
            k: state.get(k) for k in ('presents', 'successful_source_frames', 'configuration_generation')})
        if (not reply['ok'] or not isinstance(feed.get('outputs'), list)
                or not live['ok'] or state.get('available') is False):
            raise RuntimeError(f'Unavailable Scene Feed toggle snapshot: {label}')
        requested = feed.get('requested')
        if not isinstance(requested, dict) or not all(k in requested for k in SCENE_SETTINGS):
            raise RuntimeError('Toggle requires complete Scene Feed requested settings')
        if (type(requested['NRSceneFeed']) is not bool or type(requested['NRUnifiedDLSSSR']) is not bool
                or type(requested['NRDLSSSRMode']) is not int or not 0 <= requested['NRDLSSSRMode'] <= 7
                or feed.get('comparison') not in ('auto', 'estimated', 'native') or 'comparison' in requested):
            raise RuntimeError('Invalid Scene Feed toggle setting type or value')
        settings = state['settings']
        for k in requested:
            if k in settings and json.dumps(settings[k]) != json.dumps(requested[k]):
                raise RuntimeError(f'Conflicting {k} at {label}')
        if image:
            sample[label + '_evidence']['image'] = image(label, end)
        return requested | {'comparison': feed['comparison']}

    def verify(label, expected):
        actual = snapshot(label, stop if label == 'restored' else limit)
        changed = sorted(k for k in actual.keys() | expected.keys() if k not in actual or k not in expected
                         or json.dumps(actual[k], sort_keys=True) != json.dumps(expected[k], sort_keys=True))
        if changed:
            raise RuntimeError(f'Unexpected requested settings at {label}: {changed}')

    def change(label, value, end):
        if comparison:
            reply = sample[label] = client.scene_feed('compare', source=value, deadline=deadline(end))
            if not reply['ok']:
                raise RuntimeError(f"comparison={value} rejected: {reply.get('reason')}")
            if reply.get('scene_feed', {}).get('comparison') != value:
                raise RuntimeError('Unexpected comparison business receipt')
            return
        reply = sample[label] = client.set(key, value, deadline=deadline(end))
        if not reply['ok'] or reply.get('status') != 'applied':
            raise RuntimeError(f"{key}={value} rejected: {reply.get('status')}")
        request = reply.get('requested', {})
        if request.get('key') != key or json.dumps(request.get('value')) != json.dumps(value):
            raise RuntimeError(f'Unexpected {key} business receipt')

    before = snapshot('before', limit)
    if not comparison and type(before.get(key)) is not bool:
        raise RuntimeError(f'The running add-on did not report a Boolean value for {key}')
    old = before[key]
    if comparison:
        if old not in ('auto', 'estimated'):
            raise RuntimeError('Motion toggle requires auto or estimated as its initial comparison')
        new = 'estimated' if old == 'auto' else 'auto'
    else:
        new = not old
    try:
        change('set', new, limit)
        verify('after', before | {key: new})
    finally:
        # Never repeat a lost mutation or overwrite a value no longer held by this trial.
        receipt = sample.get('set', {})
        if receipt.get('ok') and (comparison or receipt.get('status') == 'applied'):
            try:
                guard = client.scene_feed('read', deadline=deadline(stop))
                feed = guard.get('scene_feed', {})
                current = sample['restore_guard'] = feed.get('requested', {})
                source = sample['restore_guard_comparison'] = feed.get('comparison')
                if not guard['ok'] or json.dumps(source if comparison else current.get(key)) != json.dumps(new):
                    raise RuntimeError(f'Cannot confirm ownership of {key} before restoration')
                change('restore', old, stop)
                verify('restored', before)
            except BaseException as error:
                sample['restore_error'] = repr(error)
                raise


def verify_profile_scope(out, owner, target):
    # The wrapper owns this fresh directory until the game exits. A marker in
    # the user's install or an isolated output from a different run is insufficient.
    from guard import _plain_path
    proof = target.get('profile_slot_scope')
    runtime = out.parent.parent / 'reshade-runtime'
    if (not isinstance(proof, dict) or Path(target.get('ordinary_runtime_directory', '')) != runtime
            or runtime.drive.upper() != CAPTURE_DRIVE or not runtime.is_relative_to(ROOT / 'tmp')
            or proof.get('plan_sha256') != runner.sha(out.parent / 'scene-feed-plan.json')
            or read(out / 'source-manifest.json')['target_sha256'] != runner.sha(out / 'target.json')
            or read(out / 'target.json') != target):
        raise RuntimeError('Profile Slot capture requires a sealed, isolated runner target')
    runner.output_lifecycle.require_open_game_capture(out)
    process = read(out / 'automatic-capture-process.json')
    loaded = read(out / 'loaded-module.json')
    addon = Path(owner['path']).parent / 'renodx-dlss5.addon64'
    if target.get('game') == 'bg3-vulkan':
        addon = out.parent.parent / 'fixture' / addon.name
        scene = read(out / 'scene.json')
        if (target.get('steam_scene') != 'continue-save' or not target.get('save_sha256')
                or scene.get('save_sha256') != target['save_sha256']
                or Path(target.get('external_addon_path', '')) != addon):
            raise RuntimeError('Expected a confirmed BG3 Continue save and the isolated external add-on')
    # The runner records the direct child it owns. In a Windows venv this is
    # the redirector, which launches this script in the interpreter below it.
    parent = read(out / 'artifact-lifecycle.json').get('ownerPid')
    child = os.getpid() if parent == os.getppid() else os.getppid()
    if (not runner.acceptance_owner_is_parent(parent) or process.get('pid') != child
            or Path(process.get('script', '')) != Path(__file__).resolve()
            or process.get('sha256') != target['capture_script_sha256']
            or loaded.get('pid') != owner['pid'] or Path(loaded.get('path', '')) != addon
            or not re.fullmatch(r'[a-f0-9]{64}', target.get('addon_sha256') or '')
            or loaded.get('sha256') != target['addon_sha256']):
        raise RuntimeError('Profile Slot runner or loaded add-on identity changed')
    scope = _plain_path(runtime / 'nr-nexus-dev-isolated-output')
    info = scope.stat()
    if (not scope.is_dir() or type(proof.get('volume')) is not int or type(proof.get('file_id')) is not int
            or not info.st_ino or (proof['volume'], proof['file_id']) != (info.st_dev, info.st_ino)):
        raise RuntimeError('Profile Slot isolation directory changed')


def read_profile(client, check, stop):
    while True:
        check()
        reply = client.profile_slot(deadline=min(stop, time.monotonic() + client.timeout))
        state = reply.get('profile', {})
        if not reply['ok'] or reply.get('status') != 'observed' or state.get('save_failed') is not False:
            raise RuntimeError('Profile Slot status unavailable or save failed')
        if state.get('pending') is True or state.get('applying') is True or state.get('dirty') is True:
            time.sleep(.05)
            continue
        if (state.get('loaded') is not True or state.get('isolated') is not True
                or any(state.get(key) is not False for key in ('pending', 'applying', 'dirty'))
                or any(type(state.get(key)) is not int or state[key] < 0 for key in ('serial', 'revision'))
                or state.get('saved') is not (state['revision'] > 0)
                or ('active' not in state or state['active'] is not None and
                    (type(state['active']) is not int or not 1 <= state['active'] <= 6))
                or any(not isinstance(state.get(k), list) or len(state[k]) != n
                       or any(type(value) is not bool for value in state[k]) for k, n in (('populated', 6), ('modified', 3)))):
            raise RuntimeError('Profile Slot storage is not isolated or returned incomplete evidence')
        return state


def profile_step(step, client, check, stop, confirm):
    before = step['before'] = read_profile(client, check, stop)
    action, _, value = step['action'].partition(':')
    if action == 'status':
        step['after'] = before
        return
    slot = int(value)
    if before.get('writable') is not True or not before['populated'][slot - 1]:
        raise RuntimeError('Cannot apply a read-only or empty Profile Slot')
    check()
    reply = step['receipt'] = client.profile_slot(action, slot, confirm=action == 'restore' and confirm,
                                                  deadline=min(stop, time.monotonic() + client.timeout))
    if not reply['ok'] or reply.get('profile', {}).get('isolated') is not True:
        raise RuntimeError(f"Profile Slot request rejected: {reply.get('reason')}")
    after = step['after'] = read_profile(client, check, stop)
    if action == 'restore' and not before['modified'][slot - 1]:
        if (reply.get('status') != 'unchanged' or reply.get('reason') != 'official_defaults'
                or any(after[k] != before[k] for k in ('serial', 'revision', 'active', 'modified'))):
            raise RuntimeError('Expected unchanged official defaults')
        return
    if (reply.get('status') != 'accepted' or after['saved'] is not True
            or any(type(reply.get(k + '_before')) is not int or reply[k + '_before'] != before[k]
                   or after[k] <= before[k] for k in ('serial', 'revision'))
            or after['active'] != (slot if action == 'switch' else before['active'])
            or (action == 'restore' and after['modified'][slot - 1])):
        raise RuntimeError('Profile Slot request has no matching saved revision')


@contextmanager
def native_view_sample(sample, client, check, stop):
    """Use one bounded observation per sample, checking its generation before requesting stop."""
    evidence = sample['native_view'] = {}

    def request(label, action, expected=None, limit=stop):
        check(limit)
        entry = evidence[label] = dict(begin_qpc=clock())
        reply = client.native_ui_alpha_preflight(action, deadline=min(limit, time.monotonic() + client.timeout))
        entry.update(end_qpc=clock(), **{k: v for k, v in reply.items() if k != 'state'})
        if (not reply['ok'] or reply.get('status') != 'observed' or type(reply.get('active')) is not bool
                or not isinstance(reply.get('reason'), str)):
            raise RuntimeError(f"Native view {action} rejected or unavailable: {reply.get('reason')}")
        integer(reply.get('generation'), 'generation', 0, 2**64 - 1)
        integer(reply.get('events'), 'events', 0, 2**32 - 1)
        integer(reply.get('consumer_calls'), 'consumer_calls', 0, reply['events'])
        if expected is not None and reply['generation'] != expected:
            raise RuntimeError('Native view generation changed')
        return reply

    check()
    current = client.status(deadline=min(stop, time.monotonic() + client.timeout))
    state = current.get('state', {})
    if not current['ok'] or state.get('available') is False or state.get('settings', {}).get('NeuralUplift') is not False:
        raise RuntimeError('Native view requires NeuralUplift=false')
    prior = request('before', 'status')
    if prior['active']:
        raise RuntimeError('Native view preflight is already active')
    generation = prior['generation'] + 1
    armed = request('arm', 'arm', generation)
    if not armed['active']:
        raise RuntimeError('Native view preflight did not start')
    try:
        yield
    finally:
        # The consumer or event limit normally closes the trace before this check.
        # Preserve that terminal reason instead of overwriting it with an unnecessary stop.
        final = request('status', 'status', generation, stop + 2)
        if final['active']:
            final = request('stop', 'stop', generation, stop + 2)
            if final['active'] or final['reason'] != 'stopped':
                raise RuntimeError('Native view preflight stop was not confirmed')
        elif final['reason'] not in ('consumer_limit', 'event_limit'):
            raise RuntimeError(f"Native view preflight ended unexpectedly: {final['reason']}")


def capture(run):
    out, owner, _, remaining = context(run, __file__, static_budget=False)
    stop = time.monotonic() + remaining - 3
    runner.output_lifecycle.require_open_game_capture(out)
    target = read(out / 'target.json')
    plan = load_plan(out, target['game'], steam_scene=target.get('steam_scene'))
    # A passive window probe has no camera input or gameplay claim.
    forest_window = target['game'] == 'the-forest' and target.get('steam_scene') == 'window'
    re4_passive = target['game'] == 're4-dx12' and target.get('steam_scene') in (
        'window', 'title-probe', 'story-probe', 'continue-probe')
    if not forest_window and not re4_passive:
        camera_sweep.verify_scene(out, owner)
    mode, options = plan['mode'], plan['options']
    enable_nr = options.get('enable_nr_after_entry', False)
    arm_options = ({'frames': options['frames']} if mode == 'replay'
                   else {k: v for k, v in options.items() if k not in ('sparse_guides', 'enable_nr_after_entry')})
    if enable_nr:
        stop -= 4  # Reserve time to restore and read back the original setting.
    review = out / runner.output_lifecycle.CAPTURE_REVIEW
    review.mkdir(exist_ok=True)
    if review.resolve(strict=True) != review:
        raise ValueError('Scene Feed captures must remain inside the protected run')
    receipt = out / 'scene-feed.json'
    if receipt.exists() or (out / 'capture-complete.json').exists():
        raise FileExistsError('Scene Feed capture already attempted')
    scene = target.get('steam_scene') or target['scenario']
    meta = dict(identity=owner, game=target['game'], scene=scene, plan=plan,
                script_sha256=target['capture_script_sha256'], qpc_frequency=clock('QueryPerformanceFrequency'),
                commands=[], samples=[], complete=False)
    if forest_window:
        meta['scene_evidence'] = 'window_only'
    if target['game'] == 'witcher3':
        if scene != 'smoke' or not target.get('save_sha256'):
            raise ValueError('Witcher SR observations require the protected smoke save')
        meta['save_sha256'] = target['save_sha256']
        if target.get('witcher_upscaler_probe'):
            probe = read(out / 'game-upscaler.json')
            if probe.get('pid') != owner['pid'] or not isinstance(probe.get('enabled'), dict):
                raise ValueError('Witcher upscaler report is not from the captured game')
            meta['game_upscaler'] = {k: v for k, v in probe['enabled'].items() if type(v) is bool}

    def check(deadline=stop):
        if time.monotonic() >= deadline or (out / 'capture-cancel.json').exists():
            raise TimeoutError('Scene Feed cancelled or past its protected deadline')
        desktop.require_foreground(owner, 'Scene Feed capture')

    def journal(kind, **values):
        request = values.get('request', {})
        if request.get('op') == 'profile_slot' and request.get('action') != 'status':
            # Client calls this before each send, including the second restore confirmation.
            check()
            verify_profile_scope(out, owner, target)
        if 'response' in values:
            reply = values['response']
            values = {k: reply[k] for k in ('id', 'ok', 'status', 'reason', 'code') if k in reply}
        meta['commands'].append(dict(kind=kind, qpc=clock(), **values))

    # Delay only diagnostic traffic. A cold game may expose a swapchain long
    # before its renderer can answer GUI-thread requests. The wait itself is
    # never scene or SR success evidence.
    if options.get('warmup_seconds'):
        warmup_end = time.monotonic() + options['warmup_seconds']
        if warmup_end >= stop:
            raise TimeoutError('Warm-up exceeds the protected capture duration')
        meta['warmup'] = dict(seconds=options['warmup_seconds'], begin_qpc=clock())
        while time.monotonic() < warmup_end:
            check()
            time.sleep(min(.25, max(0, warmup_end - time.monotonic())))
        check()
        meta['warmup']['end_qpc'] = clock()
    client = development_client(owner, journal)
    recorder = client.upscaled_replay_capture if mode == 'replay' else client.scene_feed
    restore_nr = False

    def set_nr(enabled):
        nonlocal restore_nr
        label = 'enable_nr' if enabled else 'restore_nr'
        limit = stop if enabled else stop + 6
        check(limit)
        reply = client.set('NeuralUplift', enabled, deadline=min(limit, time.monotonic() + client.timeout))
        meta[label] = dict(receipt=reply)
        if not reply['ok'] or reply.get('status') not in ('applied', 'unchanged'):
            raise RuntimeError(f"NeuralUplift={enabled} rejected: {reply.get('status')}")
        if enabled:
            restore_nr = True
        state = reply.get('state', {})
        if state.get('available') is not False and state.get('settings', {}).get('NeuralUplift') is not enabled:
            raise RuntimeError(f'NeuralUplift={enabled} receipt does not match the request')
        check(limit)
        current = meta[label]['readback'] = client.status(deadline=min(limit, time.monotonic() + client.timeout))
        settings = current['state'].get('settings', {})
        if not current['ok'] or current['state'].get('available') is False or settings.get('NeuralUplift') is not enabled:
            raise RuntimeError(f'Failed to verify NeuralUplift={enabled} after set')
        if enabled and mode == 'replay':
            check_replay_settings(settings)
        return current['state']

    def command(action, **args):
        # Leave a bounded interval for retiring an accepted recorder on our own timeout.
        limit = stop + 2 if action == 'cancel' else stop
        check(limit)
        if mode == 'census' and action in ('arm', 'status', 'cancel'):
            action = 'census_' + action
        response = recorder(action, deadline=min(limit, time.monotonic() + client.timeout), **args)
        if not response['ok']:
            sample['rejected'] = {k: v for k, v in response.items() if k != 'state'}
            raise RuntimeError(f"Scene Feed {action} rejected: {response.get('reason', 'unknown')}")
        return response['capture' if mode == 'replay' else 'scene_feed']

    def observe(label):
        feed = command('read')
        # The DEV worker returns both snapshots as null if the renderer
        # holds the lock. Keep that read and try once before sampling DLSS.
        if (options.get('sr_status') and feed.get('nr_stages', False) is None
                and isinstance(feed.get('dx12'), dict) and feed['dx12'].get('sr', False) is None
                and isinstance(feed.get('outputs'), list)):
            sample[label + '_busy'] = feed
            feed = command('read')
        sample[label] = feed
        if mode != 'census' and not isinstance(feed.get('outputs'), list):
            raise RuntimeError('Missing Scene Feed outputs')
        if options.get('sr_status'):
            from scene_feed_performance import preset_evidence
            check()
            start = clock()
            response = client.sr_output_marker('status', deadline=min(stop, time.monotonic() + client.timeout))
            if not response['ok']:
                raise RuntimeError('SR status request failed')
            sample[label + '_dlss'] = dict(begin_qpc=start, end_qpc=clock(), **preset_evidence(response))
            for name in ('ffx', 'fsr2'):
                if isinstance(response.get(name), dict):
                    sample[label + '_dlss'][name] = {k: v for k, v in response[name].items()
                                                     if type(v) in (bool, int, float)}
            if target['game'] == 'bg3-vulkan':
                # Keep provider rejection and marker state separate from the current NR consumer.
                sample[label + '_dlss']['vulkan'] = {k: response.get(k) for k in (
                    'vk_rejections', 'present_sr', 'marker')}

    def turn(pulses=36, *, end=stop):
        # Match the continuous phase probe, retaining actual input times independently of frame time.
        for _ in range(pulses):
            check(end)
            before = clock()
            desktop.move_camera(owner, 4, 0)
            sample['inputs'].append(dict(dx=4, begin_qpc=before, end_qpc=clock()))
            time.sleep(.006)

    collectors = ExitStack()
    try:
        check()
        spatial = target['game'] == 'bg3-vulkan'
        live = client.status(spatial=spatial, deadline=min(stop, time.monotonic() + client.timeout))
        meta['initial_state'] = live['state']
        if not live['ok'] or live['state'].get('available') is False:
            raise RuntimeError('Live DEV settings unavailable')
        settings = live['state'].get('settings', {})
        if mode == 'replay':
            check_replay_settings(settings)
        if enable_nr:
            if settings.get('NeuralUplift') is not False:
                raise RuntimeError('--enable-nr-after-entry requires initial NeuralUplift=false')
            meta['pre_enable_state'] = meta.pop('initial_state')
            meta['initial_state'] = set_nr(True)
        if options.get('stray_meow_prompt'):
            stray_meow_route(out, owner, review, check, stop, meta.setdefault('stray_meow_route', {}))
        samples = plan['samples']
        actions = options.get('profile_slots')
        if actions:
            verify_profile_scope(out, owner, target)
            meta['profile_steps'] = []
            samples = samples * len(actions)
        if options.get('measure'):
            from scene_feed_performance import measure
            measure(out, owner, target, meta, client, check, stop)
            samples = []
        if options.get('sparse_guides'):
            import vfg_capture
            from scene_feed_performance import PROVIDERS
            etl = out / 'vfg-display.etl'
            if etl.exists() or (review / etl.name).exists() or (out / 'vfg-trace-intent.json').exists():
                raise FileExistsError('Guide trace already exists')
            # Include writer identities so the SDK patch can be joined to a physical display.
            providers = PROVIDERS + '{8A49D7D5-C525-4EAD-8E27-EF88A9F5F8D9} 0xffffffffffffffff 5\n'
            trace = collectors.enter_context(vfg_capture.trace(out, owner, 256, providers_text=providers))
        for index, motion in enumerate(samples, 1):
            sample = dict(name=f'{index:02}-{motion}', inputs=[], complete=False)
            meta['samples'].append(sample)
            check()
            if actions:
                group, offset = divmod(index - 1, len(plan['samples']))
                sample['profile_step'] = group + 1
                if not offset:
                    step = dict(action=actions[group], begin_qpc=clock())
                    meta['profile_steps'].append(step)
                    profile_step(step, client, check, stop, options['confirm_restore'])
                    step['end_qpc'] = clock()
                sample['begin_qpc'] = clock()
            time.sleep(.45)
            if mode != 'replay' and 'toggle' not in options:
                observe('before')
            if 'toggle' in options:
                image = None
                if options.get('stray_meow_prompt'):
                    image = lambda label, end: prompt_image(review, sample['name'] + '-meow-' + label,
                                                            owner, check, end)
                toggle_read(sample, options['toggle'], client, check, stop, turn if motion == 'turn' else None,
                            image=image)
            elif mode == 'read':
                with native_view_sample(sample, client, check, stop) if options.get('native_view') else nullcontext():
                    if motion == 'turn':
                        turn()
                    else:
                        time.sleep(.25)
                observe('after')
            else:
                folder = review / sample['name']
                folder.mkdir()
                sample['arm'] = command('arm', output_directory=str(folder), **arm_options)
                try:
                    collect(sample, folder, mode, options, command, turn if motion == 'turn' else None)
                except Exception:
                    # Cancel only an acknowledged arm. Never replay a lost command.
                    latest = sample.get('status', sample['arm'])
                    session = sample['arm'].get('session')
                    if mode != 'census' or (session and latest.get('session') == session):
                        try:
                            sample['cancel'] = command('cancel')
                        except Exception as error:
                            sample['cancel_error'] = str(error)
                    raise
                if mode == 'census':
                    tools = str(ROOT / 'tools' / 'scene-feed')
                    if tools not in sys.path:
                        sys.path.insert(0, tools)
                    from dash_census import verify_capture
                    census = sample['census'] = verify_capture(folder, sample['status'], owner['pid'])
                    census['sha256'] = runner.sha(folder / census['file'])
                    sample['frames'] = census.pop('frames')
                if mode in ('dx11', 'census'):
                    observe('after')
            check()
            if actions:
                if options.get('slot_images'):
                    image = review / (sample['name'] + '-slot.png')
                    if image.exists() or image.is_symlink():
                        raise RuntimeError('Profile Slot review image already exists')
                    begin = clock()
                    stats = desktop.capture(owner, image, activate=False)
                    sample['slot_image'] = dict(begin_qpc=begin, end_qpc=clock(), sha256=runner.sha(image), **stats)
                    check()
                live = client.status(spatial=spatial, deadline=min(stop, time.monotonic() + client.timeout))
                if not live['ok'] or live['state'].get('available') is False:
                    raise RuntimeError('Profile Slot configuration unavailable during observation')
                sample['configuration'] = {k: live['state'].get(k) for k in (
                    'settings', 'plan', 'adaptive', 'configuration_generation', 'presents', 'successful_source_frames',
                    'independent_fg', 'nvidia_vfg', 'streamline', 'output_framerate')}
                if spatial:
                    sample['configuration'].update({k: live['state'].get(k) for k in (
                        'sampled_ns', 'stages', 'vulkan_stage_execution', 'vulkan_nr_gpu', 'vulkan_mixed_association')})
                latest = sample['profile'] = read_profile(client, check, stop)
                if any(latest[k] != step['after'][k] for k in ('active', 'serial', 'revision', 'modified')):
                    raise RuntimeError('Profile Slot changed during scene observation')
                sample['end_qpc'] = clock()
            sample['complete'] = True
            runner.dump(receipt, meta)
        if options.get('sparse_guides'):
            # Samples are published on the next use of the same retired ring slot.
            time.sleep(.25)
            collectors.close()
            if not trace.get('stopped') or not trace.get('etl_sha256'):
                raise RuntimeError('Missing closed guide ETL')
            etl.rename(review / etl.name)
            meta['trace'] = dict(file=etl.name, sha256=trace['etl_sha256'], session=trace['session'])
        check()
    except BaseException as error:
        meta['error'] = repr(error)
        raise
    finally:
        try:
            collectors.close()
            if restore_nr:
                set_nr(False)
            meta['complete'] = 'error' not in meta
        except BaseException as error:
            meta['restore_error'] = repr(error)
            raise
        finally:
            runner.dump(receipt, meta)
    check(stop + 6 if enable_nr else stop)
    runner.dump(out / 'capture-complete.json', dict(pid=owner['pid'], completed=True))


def collect(sample, folder, mode, options, command, turn):
    count = options['frames']
    if mode == 'census':
        arm = sample['arm']
        integer(arm['session'], 'census session', 1, 2**64 - 1)
        if arm['requested'] != count or arm['error']:
            raise RuntimeError('Unexpected census arm receipt')
    if mode == 'replay':
        parent = folder
        folder = Path(sample['arm']['directory']).resolve(strict=True)
        if folder.parent != parent or sample['arm']['requested'] != count:
            raise RuntimeError('Unexpected D3D12 replay arm directory or count')
    sample['directory'] = str(folder)
    if sample['arm'].get('passes'):
        sample['first_passes'] = sample['arm']['passes']
    progress = sample['progress'] = []
    last_turn_count = 0
    if turn and (mode in ('dx11', 'census') or options.get('enable_nr_after_entry')):
        # Short captures can finish inside the first status/download round trip.
        turn(6)
    while True:
        data = sample['status'] = command('status')
        if data.get('passes') and 'first_passes' not in sample:
            sample['first_passes'] = data['passes']
        if data['requested'] != count:
            raise RuntimeError('Recorder request changed')
        if mode == 'replay':
            if data['status'] in ('failed', 'rejected') or Path(data['directory']).resolve(strict=True) != folder:
                raise RuntimeError(f"Replay rejected or changed: {data.get('reason')}")
            recorded = data['recorded']
            done = data['status'] == 'complete'
        else:
            if data['error']:
                raise RuntimeError(f"Scene Feed recorder failed: {data['error']}")
            recorded = data['captured']
            if mode == 'census':
                if data['session'] != arm['session'] or data['schema'] != arm['schema']:
                    raise RuntimeError('Census session changed')
                done = not data['armed'] and data['pending'] == 0
            else:
                done = data['saved'] == count and data['ready'] == data['pending'] == 0
        point = dict(recorded=recorded, saved=data['saved'])
        if not progress or any(progress[-1][key] != value for key, value in point.items()):
            progress.append(dict(qpc=clock(), **point))
        if done:
            if recorded != count or data['saved'] != count:
                raise RuntimeError('Incomplete recorder receipt')
            if turn and not sample['inputs']:
                raise RuntimeError('Recorder finished before the first camera movement')
            break
        # A missing shader or stalled copy must not keep the camera turning for the whole hold.
        if turn and last_turn_count < recorded < count and (mode != 'replay' or recorded >= 4):
            if mode == 'census':
                turn(12)  # Keep polling the bounded download queue during longer camera sweeps.
            else:
                turn()
            last_turn_count = recorded
        else:
            time.sleep(.1 if mode == 'census' else .025)
    if mode != 'census':
        sample['frames'] = verify_replay(folder, count) if mode == 'replay' else verify_dx11(folder, options)


if __name__ == '__main__':
    if sys.argv[1:2] == ['prepare']:
        print(prepare(sys.argv[2:]))
    else:
        capture(Path(sys.argv[1]))
