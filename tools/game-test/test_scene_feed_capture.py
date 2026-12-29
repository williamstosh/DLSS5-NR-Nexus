"""Synthetic protected runs and DEV replies. No game, desktop input or GPU."""
from contextlib import contextmanager
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

import scene_feed_capture as capture
from static_capture import read

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dev_control import Client, OutcomeUnknown
from project_temp import project_temporary_directory


class SceneFeedTests(unittest.TestCase):
    def setUp(self):
        temp = project_temporary_directory()
        self.addCleanup(temp.cleanup)
        self.base = Path(temp.name)
        self.enterContext(patch.object(capture, 'CAPTURE_DRIVE', self.base.drive.upper()))
        self.owner = dict(pid=42, created=55, hwnd=66, path='game.exe')
        self.requests = []
        self.fault = None
        self.enabled = False
        self.stage = 2
        self.requested = None
        self.comparison = 'auto'

    def prepare(self, *args):
        return capture.prepare(['--output-root', str(self.base), *args])

    def test_camera_pans_require_the_bound_checkpoint(self):
        folder = self.prepare('--mode', 'read', '--measure', '--samples', 'pan-right', 'pan-left')
        plan = capture.load_plan(folder / 'run', 're4-dx12', steam_scene='checkpoint')
        self.assertEqual(plan['samples'], ['pan-right', 'pan-left'])
        with self.assertRaises(ValueError):
            capture.load_plan(folder / 'run', 're4-dx12', steam_scene='window')
        with self.assertRaises(ValueError):
            capture.load_plan(folder / 'run', 'stray', steam_scene='inside-wall-slot-2')
        with self.assertRaises(ValueError):
            capture.validate_plan('read', ['pan-left'], {})

    def test_layer_pixels_follow_the_protected_measurement_scope(self):
        folder = self.prepare('--mode', 'read', '--measure', '--layer-pixels', '320', '84')
        plan = capture.load_plan(folder / 'run', 're4-dx12', steam_scene='checkpoint')
        self.assertEqual(plan['options']['layer_pixels'], [320, 84])
        with self.assertRaises(ValueError):
            capture.load_plan(folder / 'run', 're4-dx12', steam_scene='window')
        with self.assertRaises(ValueError):
            capture.validate_plan('read', ['static'], {'layer_pixels': [0, 0]})
        with self.assertRaises(ValueError):
            capture.validate_plan('read', ['static'], dict(plan['options'], layer_pixels=[16321, 0]))

    def start(self, mode='dx11', samples=('static',), game='stray', enable_nr=False, measure=False, toggle=None,
              sr_status=False, profile_slots=None, native_view=False, slot_images=False, stray_meow_prompt=False, warmup_seconds=None,
              sparse_guides=False):
        extra = ['--shader', '0x3DE48FAE', '--frames', '2'] if mode == 'dx11' else []
        if sparse_guides:
            extra.append('--sparse-guides')
        if measure:
            extra.append('--measure')
        if sr_status:
            extra.append('--sr-status')
        if warmup_seconds is not None:
            extra.extend(['--warmup-seconds', str(warmup_seconds)])
        if native_view:
            extra.append('--native-view')
            self.native = dict(generation=7, active=False, events=0, consumer_calls=0, reason='idle')
        if enable_nr:
            extra.append('--enable-nr-after-entry')
        if toggle:
            extra.extend(['--toggle', toggle])
            self.requested = dict(NRSceneFeed=toggle not in ('taa', 'feed'), NRDLSSSRMode=0, NRMotionEstimator=0,
                                  NRScenePictureLayers=False, NRSceneInterfaceStands=False,
                                  NRIndependentFG=1, NRUnifiedDLSSSR=False, NRFrameGenerationInput=0,
                                  NRIndependentFGBackend=1, NRDLSSMFGModel=2)
        if stray_meow_prompt:
            extra.append('--stray-meow-prompt')
        if profile_slots:
            self.owner['path'] = str(self.base / 'game.exe')
            extra.extend(['--profile-slots', *profile_slots])
            if slot_images:
                extra.append('--slot-images')
            if any(a.startswith('restore:') for a in profile_slots):
                extra.append('--confirm-restore')
        output = self.prepare('--mode', mode, '--samples', *samples, *extra)
        if game == 'witcher3':
            output = output / 'acceptance-20261227T093000Z' / 'game-runs'
            output.mkdir(parents=True)
        self.out = capture.runner.output_lifecycle.open_game_capture(capture.ROOT, output / 'run')
        scene = {'stray': 'dead-city', 're4-dx12': 'window', 'the-forest': 'window'}.get(game, 'continue')
        if stray_meow_prompt:
            scene = 'inside-wall-slot-2'
        script = Path(capture.__file__)
        target = dict(game=game, steam_scene=scene, executable=self.owner['path'],
                      capture_script=str(script), capture_script_sha256=capture.runner.sha(script),
                      capture_hold_seconds=30)
        if game == 'witcher3':
            del target['steam_scene']
            target.update(scenario='smoke', save_sha256='a' * 64, witcher_upscaler_probe=True)
            self.save('game-upscaler.json', dict(pid=42, enabled=dict(dlss=True, dlss_fg=True, rr=False)))
        if profile_slots:
            self.scope = self.base / 'reshade-runtime' / 'nr-nexus-dev-isolated-output'
            self.scope.mkdir(parents=True)
            info = self.scope.stat()
            proof = dict(volume=info.st_dev, file_id=info.st_ino, plan_sha256=capture.runner.sha(output / 'scene-feed-plan.json'))
            target.update(profile_slot_scope=proof, ordinary_runtime_directory=str(self.scope.parent), addon_sha256='f' * 64)
            self.save('loaded-module.json', dict(pid=42, path=str(self.base / 'renodx-dlss5.addon64'), sha256='f' * 64))
            self.save('automatic-capture-process.json', dict(pid=capture.os.getpid(), script=str(script),
                                                            sha256=target['capture_script_sha256']))
            self.enterContext(patch.object(capture.os, 'getppid', return_value=capture.os.getpid()))
            self.profile = dict(loaded=True, writable=True, isolated=True, active=2, populated=[True] * 6,
                                modified=[True, False, False], pending=False, applying=False, dirty=False, saved=True,
                                save_failed=False, serial=2, revision=8, lite_effective=False)
            self.waiting = False
        if stray_meow_prompt:
            target['save_sha256'] = 'a' * 64
        self.save('target.json', target)
        self.save('source-manifest.json', dict(target_sha256=capture.runner.sha(self.out / 'target.json')))
        self.save('owned-process.json', self.owner)
        self.save('capture-ready.json', dict(pid=42, identity=self.owner, time=capture.runner.stamp(),
                                             automatic_foreground=True))
        self.save('scene.json', dict(scene=scene, identity=self.owner, api='d3d12', evidence='known_checkpoint'))
        if stray_meow_prompt:
            self.save('scene.json', dict(scene=scene, identity=self.owner, slot=2, saved_file_sha256='a' * 64))

    def save(self, name, obj):
        capture.runner.dump(self.out / name, obj)

    def profile_exchange(self, request, reply):
        action = request['action']
        slot = request.get('slot')
        if self.fault == 'profile-outside':
            self.profile['isolated'] = False
        if action == 'status':
            if self.waiting:
                self.waiting = False
                if self.fault == 'profile-cancel':
                    (self.out / 'capture-cancel.json').touch()
                reply.update(profile=dict(self.profile, pending=True, saved=False))
                return
        elif action == 'restore' and not self.profile['modified'][slot - 1]:
            reply.update(status='unchanged', reason='official_defaults')
        elif action == 'restore' and 'confirm' not in request:
            reply.update(ok=False, status='confirmation_required', identity={'configuration_generation': 17},
                         changes=dict(restore_official_slot=slot, serial=self.profile['serial'], revision=self.profile['revision']))
            if self.fault == 'profile-proposal':
                (self.out / 'capture-cancel.json').touch()
        else:
            if self.fault == 'profile-lost':
                raise TimeoutError()
            reply.update(status='accepted', serial_before=self.profile['serial'], revision_before=self.profile['revision'])
            self.waiting = True
            self.profile['serial'] += 1
            if self.fault != 'profile-stale':
                self.profile['revision'] += 1
            if action == 'restore':
                self.assertEqual(request['confirm']['changes']['restore_official_slot'], slot)
                self.profile['modified'][slot - 1] = False
            else:
                self.profile.update(active=slot, lite_effective=slot == 1)
        reply.update(profile=self.profile)

    def exchange(self, payload, deadline):
        request = json.loads(payload)
        self.requests.append(request)
        reply = dict(id=request['id'], ok=True, status='observed',
                     state=dict(pid=42, process_created='55', available=True,
                                settings=dict(NRPasses=2, NRHookPoint=0, NRPass2Stage=self.stage,
                                              NeuralUplift=self.enabled)))
        if request['op'] == 'native_ui_alpha_preflight':
            action = request['action']
            if action == 'arm':
                self.native.update(generation=self.native['generation'] + 1, active=True, events=0,
                                   consumer_calls=0, reason='observing')
                if self.fault == 'view-lost':
                    raise TimeoutError()
            elif action == 'status' and self.native['active']:
                self.native.update(events=11, consumer_calls=2)
                if self.fault == 'view-limit':
                    self.native.update(events=36, consumer_calls=12, active=False, reason='consumer_limit')
                elif self.fault == 'view-rearmed':
                    self.native['generation'] += 1
                elif self.fault == 'view-retired':
                    self.native.update(active=False, reason='swapchain_lifecycle_changed')
            elif action == 'stop':
                self.native.update(active=False, reason='stopped')
            reply.update(self.native)
            return json.dumps(reply).encode()
        if request['op'] == 'profile_slot':
            self.profile_exchange(request, reply)
            return json.dumps(reply).encode()
        if request['op'] == 'set':
            if request['key'] in ('NRSceneFeed', 'NRUnifiedDLSSSR', 'NRScenePictureLayers', 'NRSceneInterfaceStands'):
                key, value = request['key'], request['value']
                self.assertIs(type(value), type(self.requested[key]))
                if self.fault == 'toggle-lost':
                    raise TimeoutError()
                if self.fault == 'toggle-denied':
                    reply.update(ok=False, status='rejected')
                    return json.dumps(reply).encode()
                if self.fault != 'toggle-ignore-restore' or value:
                    self.requested[key] = value
                reply.update(status='applied', requested=dict(key=key, value=value))
                if self.fault == 'toggle-ack' and value:
                    reply['requested']['value'] = 1
                return json.dumps(reply).encode()
            self.assertEqual(request['key'], 'NeuralUplift')
            if self.fault == 'rejected-set':
                reply.update(ok=False, status='rejected')
                return json.dumps(reply).encode()
            if self.fault != 'ignored-restore' or request['value']:
                self.enabled = request['value']
            reply.update(status='applied')
            reply['state']['settings']['NeuralUplift'] = request['value']
            if self.fault == 'wrong-ack' and request['value']:
                reply['state']['settings']['NeuralUplift'] = False
            return json.dumps(reply).encode()
        if request['op'] == 'status':
            if request.get('spatial') is True:
                reply['state'].update(sampled_ns=9, stages=[{'completion': {'current': False}}],
                                      vulkan_stage_execution=dict(present_write_submitted=19, native_sr_consumed=2,
                                                                  attachment_depth=[dict(output_generation=3,
                                                                                         sdk_silence_remaining=120)]),
                                      vulkan_nr_gpu=dict(completion=dict(current=False)),
                                      vulkan_mixed_association=dict(attempts=4))
            if hasattr(self, 'profile'):
                reply['state'].update(presents=121, successful_source_frames=61,
                                      independent_fg={'fresh': False}, streamline=None, output_framerate={'available': False})
            return json.dumps(reply).encode()
        if request['op'] == 'sr_output_marker':
            self.assertEqual(request['action'], 'status')
            reply['vk_rejections'] = {'sites': [dict(input=2, layout=5, tracked_layout=6)]}
            reply['present_sr'] = dict(motion=True, depth=False)
            reply['marker'] = dict(nr_depth=0)
            reply['ffx'] = dict(installed=2, calls=0, details='not a counter')
            reply['fsr2'] = dict(calls=0, seen_dispatch=0)
            reply['sr'] = dict(active=True, api='DX12', source='DLSS', token=3, successes=len(self.requests),
                               render_confirmed=True, render_width=2560, render_height=1440,
                               output_width=3840, output_height=2160, create_preset=11)
            return json.dumps(reply).encode()
        action = request['action']
        if action.startswith('census_'):
            if action == 'census_arm':
                self.folder = Path(request['output_directory'])
                self.assertEqual(list(self.folder.iterdir()), [])
                self.polls = 0
            if action == 'census_status':
                self.polls += 1
            done = self.polls == 2
            status = dict(schema='nr-nexus.scene-census.v1', session=7, api='d3d12' if self.polls else 'pending',
                          requested=3, captured=3 if self.polls else 0, saved=3 if done else 0,
                          pending=3 if self.polls == 1 else 0, armed=not self.polls, error='')
            if self.polls and self.fault == 'new-session':
                status['session'] += 1
            if self.fault == 'gpu' and self.polls:
                status['error'] = 'census copy failed'
            if done:
                rows = [dict(type='session', version=1, schema=status['schema'], session=7, api='d3d12', pid=42)]
                for index in range(3):
                    rows.append(dict(type='timeline', frame=8 + index, passes=[]))
                    rows.append(dict(type='burst', frame=8 + index, index=index, burst=1,
                                     dumps=[dict(resource=12, skipped='unsupported')]))
                if self.fault == 'missing':
                    rows.pop()
                (self.folder / 'census.jsonl').write_text(''.join(json.dumps(r) + '\n' for r in rows), encoding='utf-8')
            return json.dumps(dict(reply, scene_feed=status)).encode()
        if action == 'compare':
            if self.fault == 'toggle-denied':
                reply.update(ok=False, reason='denied')
            else:
                self.comparison = request['source']
                if self.fault == 'cancel-comparison':
                    (self.out / 'capture-cancel.json').touch()
                value = 'native' if self.fault == 'toggle-ack' and self.comparison == 'estimated' else self.comparison
                reply.update(scene_feed=dict(comparison=value))
            return json.dumps(reply).encode()
        if action == 'read':
            if self.fault == 'profile-drift':
                self.profile['serial'] += 1
            reply['scene_feed'] = dict(outputs=[dict(source=7)])
            if self.fault in ('busy', 'always-busy'):
                reply['scene_feed'].update(nr_stages=None, dx12=dict(sr=None))
                if self.fault == 'busy':
                    self.fault = None
            if self.requested is not None:
                feed = reply['scene_feed']
                feed['requested'] = self.requested.copy()
                feed['comparison'] = self.comparison
                feed['dx11'] = dict(commits=3, ue4_phase=dict(checks=6, prepare_failed=1, not_queued=0,
                                                             pending=2, failed=0, invalid_view=1,
                                                             mismatch=1, verified=1))
                if self.fault == 'toggle-drift' and self.requested['NRSceneFeed']:
                    feed['requested']['NRIndependentFGBackend'] = 2
                if self.fault == 'toggle-reverted' and self.requested['NRSceneFeed']:
                    self.requested['NRSceneFeed'] = False
                if self.fault == 'comparison-reverted' and self.comparison == 'estimated':
                    self.comparison = 'native'
            return json.dumps(reply).encode()
        if action == 'arm':
            if self.fault == 'lost-arm':
                raise TimeoutError()
            self.folder = Path(request['output_directory'])
            self.assertEqual(list(self.folder.iterdir()), [])
            self.polls = 0
            if request['op'] == 'upscaled_replay_capture':
                self.folder /= 'nr-replay-test'
                self.folder.mkdir()
        if action == 'status':
            self.polls += 1
        done = self.polls == (5 if self.fault == 'stall' else 2)
        if request['op'] == 'upscaled_replay_capture':
            if done:
                self.replay_files()
            reply['capture'] = dict(requested=24, recorded=24 if done else 4, saved=24 if done else 0,
                                    status='complete' if done else 'armed', directory=str(self.folder))
        else:
            if done and action != 'cancel':
                self.dx11_files()
            recorded = 0 if self.fault == 'stall' and not done else 2
            reply['scene_feed'] = dict(requested=2, captured=recorded, saved=recorded, pending=0, ready=0 if done else 1,
                                       passes=[dict(shader=1)] if not done else [],
                                       error='readback failed' if self.fault == 'gpu' else '')
        return json.dumps(reply).encode()

    def dx11_files(self):
        for frame in (7, 8):
            name = f'{frame}-5-t3.bin'
            (self.folder / name).write_bytes(b'x' if self.fault == 'short' else b'abcd')
            capture.runner.dump(self.folder / f'{frame}-5.json',
                                {'schema': 'scene-feed/1', 'api': 'd3d11', 'frame': frame, 'pass': 5,
                                 'session': 1, 'stream': 2, 'qpc': frame * 100, 'shader': '0x3DE48FAE',
                                 'candidates': [dict(file=name, row_pitch=2, height=2)], 'constant_buffers': []})

    def replay_files(self):
        for index in range(24):
            prefix = f'frame-{index}'
            rows = dict(schema='nr-nexus-upscaled-replay-v1', index=index, frames_requested=24,
                        source=6, source_generation=1, output=3, output_epoch=2, sequence=index,
                        source_ns=index if self.fault != 'clock' else 1, reset=0, complete=1, E='null')
            for plane in ('S', 'M', 'D'):
                rows[plane] = f'{prefix}.{plane}.raw'
                rows[plane + '.row_bytes'] = rows[plane + '.height'] = 1
                (self.folder / rows[plane]).write_bytes(b'd')
            (self.folder / f'{prefix}.meta').write_text('\n'.join(f'{k}={v}' for k, v in rows.items()))

    def run_capture(self):
        def client(owner, journal):
            return Client(owner['pid'], owner['created'], transport=self, identity_probe=lambda _pid: '55',
                          journal=journal)

        with (patch.object(capture, 'development_client', client),
              patch.object(capture.desktop, 'require_foreground') as foreground,
              patch.object(capture.desktop, 'move_camera') as self.move,
              patch.object(capture.time, 'sleep')):
            if self.fault == 'cancel':
                self.move.side_effect = lambda *_: (self.out / 'capture-cancel.json').touch()
            if self.fault == 'focus':
                self.move.side_effect = lambda *_: setattr(foreground, 'side_effect', RuntimeError('lost focus'))
            capture.capture(self.out)
        self.assertTrue(capture.runner.capture_complete(self.out, 42))
        return read(self.out / 'scene-feed.json')

    def test_census_drains_without_shader_or_crop_and_keeps_skipped_evidence(self):
        self.start('census', game='bridge-curse-dx12', samples=('turn',))
        sample = self.run_capture()['samples'][0]
        self.assertEqual([r.get('action') for r in self.requests],
                         [None, 'read', 'census_arm', 'census_status', 'census_status', 'read'])
        arm = self.requests[2]
        self.assertEqual(set(arm), {'id', 'op', 'action', 'output_directory', 'frames'})
        self.assertEqual([row['frame'] for row in sample['frames']], [8, 9, 10])
        self.assertEqual(sample['census']['dumps']['skipped_reasons'], {'unsupported': 3})
        self.assertTrue(sample['census']['analyzer']['verified'])
        self.assertTrue(self.move.called)

    def test_census_does_not_cancel_replaced_session(self):
        self.start('census')
        self.fault = 'new-session'
        with self.assertRaisesRegex(RuntimeError, 'session changed'):
            self.run_capture()
        self.assertEqual(self.requests[-1]['action'], 'census_status')

    def test_census_cancels_own_failed_recorder(self):
        self.start('census')
        self.fault = 'gpu'
        with self.assertRaisesRegex(RuntimeError, 'census copy failed'):
            self.run_capture()
        self.assertEqual(self.requests[-1]['action'], 'census_cancel')

    def test_census_missing_burst_fails_capture_despite_saved_count(self):
        self.start('census')
        self.fault = 'missing'
        with self.assertRaisesRegex(ValueError, 'Incomplete census frame records'):
            self.run_capture()
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_census_requires_triplets_and_verified_re4_checkpoint(self):
        self.start('census', game='re4-dx12')
        with self.assertRaisesRegex(ValueError, 'gameplay scene'):
            capture.load_plan(self.out, 're4-dx12', steam_scene='window')
        plan = capture.load_plan(self.out, 're4-dx12', steam_scene='checkpoint')
        self.assertEqual(plan['options'], {'frames': 3})
        capture.validate_plan('census', ['turn'], dict(frames=48))
        for args in (dict(frames=1), dict(frames=10), dict(frames=51), dict(frames=3, shader=0)):
            with self.assertRaises(ValueError):
                capture.validate_plan('census', ['turn'], args)

    def test_dx11_waits_for_cpu_drain_and_keeps_independent_samples_and_first_passes(self):
        self.start(samples=['static', 'turn', 'turn'])
        result = self.run_capture()
        self.assertTrue(result['complete'])
        arms = [r for r in self.requests if r.get('action') == 'arm']
        self.assertEqual(len({r['id'] for r in arms}), 3)
        self.assertEqual(len({r['output_directory'] for r in arms}), 3)
        self.assertEqual((arms[0]['shader'], arms[0]['crop_width'], arms[0]['crop_height']), (0x3de48fae, 1280, 720))
        for sample in result['samples']:
            self.assertEqual(sample['first_passes'], [dict(shader=1)])
            self.assertEqual([row['frame'] for row in sample['frames']], [7, 8])
        self.assertEqual([bool(s['inputs']) for s in result['samples']], [False, True, True])
        self.assertTrue(all(c.args == (self.owner, 4, 0) for c in self.move.call_args_list))

    def test_dx11_sparse_trace_uses_original_arm_and_closes_one_session(self):
        self.start(samples=['static', 'turn'], sparse_guides=True, enable_nr=True)

        @contextmanager
        def trace(out, owner, limit, *, providers_text):
            from scene_feed_performance import PROVIDERS
            self.assertEqual((out, owner, limit), (self.out, self.owner, 256))
            self.assertTrue(providers_text.startswith(PROVIDERS))
            self.assertIn('8A49D7D5-C525-4EAD-8E27-EF88A9F5F8D9', providers_text)
            data = dict(session='test')
            yield data
            path = out / 'vfg-display.etl'
            path.write_bytes(b'closed')
            data.update(stopped=True, etl_sha256=capture.runner.sha(path))

        with patch('vfg_capture.trace', side_effect=trace) as mocked:
            result = self.run_capture()
        self.assertEqual(mocked.call_count, 1)
        self.assertEqual(result['trace']['session'], 'test')
        self.assertEqual((self.out / 'capture-review/vfg-display.etl').read_bytes(), b'closed')
        self.assertTrue(all('sparse_guides' not in r and 'enable_nr_after_entry' not in r for r in self.requests))
        self.assertTrue(result['initial_state']['settings']['NeuralUplift'])
        self.assertFalse(result['restore_nr']['readback']['state']['settings']['NeuralUplift'])

    def test_dx11_sparse_trace_is_stopped_on_failed_arm(self):
        self.start(sparse_guides=True, enable_nr=True)
        self.fault = 'lost-arm'
        with patch('vfg_capture.trace') as trace:
            with self.assertRaises(OutcomeUnknown):
                self.run_capture()
            trace.return_value.__exit__.assert_called_once()
        self.assertFalse(self.enabled)
        self.assertFalse(read(self.out / 'scene-feed.json')['complete'])

    def test_replay_uses_existing_command_and_keeps_source_clock(self):
        self.start('replay', ['turn'], 'bridge-curse-dx12')
        sample = self.run_capture()['samples'][0]
        self.assertEqual([r['op'] for r in self.requests[1:]], ['upscaled_replay_capture'] * 3)
        self.assertEqual(sample['frames'][-1]['source_ns'], 23)
        self.assertEqual(len(sample['inputs']), 36)

    def test_replay_rejects_non_monotonic_source_clock(self):
        self.start('replay', game='bridge-curse-dx12')
        self.fault = 'clock'
        with self.assertRaisesRegex(RuntimeError, 'time or sequence'):
            self.run_capture()
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_enable_after_entry_verifies_both_transitions_and_arms_only_with_frames(self):
        self.start('replay', ['static', 'turn'], 'bridge-curse-dx12', enable_nr=True)
        result = self.run_capture()
        self.assertFalse(self.enabled)
        self.assertTrue(result['enable_nr']['readback']['state']['settings']['NeuralUplift'])
        self.assertFalse(result['restore_nr']['readback']['state']['settings']['NeuralUplift'])
        self.assertEqual([r['value'] for r in self.requests if r['op'] == 'set'], [True, False])
        for r in self.requests:
            if r.get('action') == 'arm':
                self.assertEqual(set(r), {'id', 'op', 'action', 'output_directory', 'frames'})
        turn = result['samples'][1]
        self.assertLess(turn['inputs'][0]['begin_qpc'], turn['progress'][0]['qpc'])

    def test_enable_after_entry_restores_on_recording_failure(self):
        self.start('replay', game='bridge-curse-dx12', enable_nr=True)
        self.fault = 'clock'
        with self.assertRaisesRegex(RuntimeError, 'time or sequence'):
            self.run_capture()
        self.assertFalse(self.enabled)
        self.assertEqual([r['value'] for r in self.requests if r['op'] == 'set'], [True, False])

    def test_present_second_pass_is_rejected_before_changing_settings(self):
        self.start('replay', game='bridge-curse-dx12', enable_nr=True)
        self.stage = 3
        with self.assertRaisesRegex(RuntimeError, 'NRPass2Stage=3'):
            self.run_capture()
        self.assertEqual([r['op'] for r in self.requests], ['status'])

    def test_enable_after_entry_requires_confirmed_initial_off(self):
        self.start('replay', game='bridge-curse-dx12', enable_nr=True)
        self.enabled = True
        with self.assertRaisesRegex(RuntimeError, 'initial NeuralUplift=false'):
            self.run_capture()
        self.assertEqual([r['op'] for r in self.requests], ['status'])

    def test_restore_receipt_alone_cannot_complete_capture(self):
        self.start('replay', game='bridge-curse-dx12', enable_nr=True)
        self.fault = 'ignored-restore'
        with self.assertRaisesRegex(RuntimeError, 'verify NeuralUplift=False'):
            self.run_capture()
        result = read(self.out / 'scene-feed.json')
        self.assertFalse(result['complete'])
        self.assertIn('restore_error', result)
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_read_never_arms_or_moves_in_static_mode(self):
        self.start('read', game='bridge-curse-dx12')
        sample = self.run_capture()['samples'][0]
        self.assertEqual([r.get('action') for r in self.requests], [None, 'read', 'read'])
        self.assertEqual(sample['after']['outputs'], [dict(source=7)])
        self.move.assert_not_called()

    def test_read_with_enable_uses_verified_live_state_and_accepts_present(self):
        self.start('read', enable_nr=True)
        self.stage = 3
        result = self.run_capture()
        self.assertEqual([r['op'] for r in self.requests], ['status', 'set', 'status', 'scene_feed', 'scene_feed',
                                                              'set', 'status'])
        self.assertFalse(result['pre_enable_state']['settings']['NeuralUplift'])
        self.assertTrue(result['initial_state']['settings']['NeuralUplift'])
        self.assertFalse(result['restore_nr']['readback']['state']['settings']['NeuralUplift'])
        self.assertFalse(self.enabled)

    def test_toggle_reads_missing_status_keys_and_restores_before_outer_nr(self):
        self.start('read', enable_nr=True, toggle='taa')
        result = self.run_capture()
        sample = result['samples'][0]
        self.assertEqual([(r['key'], r['value']) for r in self.requests if r['op'] == 'set'],
                         [('NeuralUplift', True), ('NRSceneFeed', True), ('NRSceneFeed', False), ('NeuralUplift', False)])
        self.assertEqual(result['plan']['options']['toggle'], 'feed')
        self.assertEqual([sample[s]['requested']['NRSceneFeed'] for s in ('before', 'after', 'restored')],
                         [False, True, False])
        self.assertEqual(sample['before']['dx11'], sample['after']['dx11'])
        self.assertEqual(sample['after']['dx11']['ue4_phase'],
                         dict(checks=6, prepare_failed=1, not_queued=0, pending=2, failed=0,
                              invalid_view=1, mismatch=1, verified=1))
        self.assertEqual(sample['set']['status'], 'applied')
        self.assertEqual(sample['restore']['status'], 'applied')
        self.move.assert_not_called()

    def test_stray_meow_prompt_matches_saved_scene_and_records_each_stage(self):
        self.start('read', samples=['static', 'turn'], toggle='interface-stands', stray_meow_prompt=True)
        def frame(owner, path, *, activate):
            self.assertEqual(owner, self.owner)
            self.assertFalse(activate)
            path.write_bytes(b'mock client image')
            return dict(width=3840, height=2160)
        with (patch.object(capture.desktop, 'key') as key,
              patch.object(capture.desktop, 'capture', side_effect=frame)):
            result = self.run_capture()
        self.assertEqual([call.args[1:] for call in key.call_args_list], [('W', 1.7)] * 3 + [('W', 1.9)])
        self.assertTrue(all(call.kwargs == {'activate': False} for call in key.call_args_list))
        route = result['stray_meow_route']
        self.assertEqual(route['save_sha256'], 'a' * 64)
        self.assertEqual(len(route['images']), 5)
        self.assertEqual(len(route['inputs']), 4)
        for sample in result['samples']:
            for name, enabled in [('before', False), ('after', True), ('restored', False)]:
                self.assertIs(sample[name]['requested']['NRSceneInterfaceStands'], enabled)
                self.assertIs(sample[name + '_window_begin']['scene_feed']['requested']['NRSceneInterfaceStands'], enabled)
                self.assertEqual(sample[name + '_evidence']['image']['prompt_visual_review'], 'pending')
            self.assertTrue(sample['complete'])

    def test_stray_meow_prompt_allows_pinned_read_only_measurement(self):
        options = dict(stray_meow_prompt=True, measure=True,
                       sampler_sha256=capture.runner.sha(Path(capture.__file__).with_name('scene_feed_performance.py')))
        self.assertEqual(capture.validate_plan('read', ['static', 'turn'], options)['options'], options)
        with self.assertRaisesRegex(ValueError, 'helper changed'):
            capture.validate_plan('read', ['static'], dict(options, sampler_sha256='0' * 64))

    def test_stray_meow_prompt_requires_matching_scope_and_save(self):
        for mode, options in [('read', dict(toggle='feed', stray_meow_prompt=True)),
                              ('read', dict(toggle='interface-stands', stray_meow_prompt=False)),
                              ('replay', dict(frames=24, stray_meow_prompt=True))]:
            with self.subTest(mode=mode, options=options), self.assertRaises(ValueError):
                capture.validate_plan(mode, ['static'], options)
        self.start('read', toggle='picture-layers', stray_meow_prompt=True)
        with self.assertRaisesRegex(ValueError, 'inside-wall-slot-2'):
            capture.load_plan(self.out, 'stray', steam_scene='dead-city')
        scene = read(self.out / 'scene.json')
        scene['saved_file_sha256'] = 'b' * 64
        self.save('scene.json', scene)
        with patch.object(capture.desktop, 'key') as key, self.assertRaisesRegex(RuntimeError, 'matching confirmed saved scene'):
            self.run_capture()
        key.assert_not_called()

    def test_toggle_picture_layers_only(self):
        self.start('read', toggle='picture-layers')
        sample = self.run_capture()['samples'][0]
        self.assertEqual(sample['after']['requested'], sample['before']['requested'] | {'NRScenePictureLayers': True})
        self.assertEqual(sample['restored']['requested'], sample['before']['requested'])

    def test_toggle_interface_stands_from_explicit_on(self):
        self.start('read', toggle='interface-stands')
        self.requested['NRSceneInterfaceStands'] = True
        sample = self.run_capture()['samples'][0]
        self.assertEqual(sample['after']['requested'], sample['before']['requested'] | {'NRSceneInterfaceStands': False})
        self.assertEqual(sample['restored']['requested'], sample['before']['requested'])

    def test_toggle_motion_is_process_local_and_records_each_turn(self):
        self.start('read', samples=['turn'], toggle='motion')
        self.comparison = 'estimated'
        sample = self.run_capture()['samples'][0]
        self.assertFalse(any(r['op'] == 'set' for r in self.requests))
        self.assertEqual([r['source'] for r in self.requests if r.get('action') == 'compare'], ['auto', 'estimated'])
        self.assertEqual(self.move.call_count, 3 * 36)
        for i, label in enumerate(('before', 'after', 'restored')):
            self.assertEqual(sample[label]['comparison'], 'auto' if i == 1 else 'estimated')
            self.assertEqual(sample[label]['requested'], self.requested)
            edge = sample[label + '_evidence']
            self.assertEqual((edge['first_input'], edge['input_count']), (i * 36, 36))
            self.assertLessEqual(edge['begin_qpc'], sample['inputs'][i * 36]['begin_qpc'])
            self.assertLessEqual(sample['inputs'][i * 36 + 35]['end_qpc'], edge['read_qpc'])

    def test_toggle_refuses_native_initial_comparison_without_mutation(self):
        self.start('read', toggle='motion')
        self.comparison = 'native'
        with self.assertRaisesRegex(RuntimeError, 'auto or estimated'):
            self.run_capture()
        self.assertFalse(any(r['op'] == 'set' or r.get('action') == 'compare' for r in self.requests))

    def test_toggle_sr_does_not_change_feed_or_mode(self):
        self.start('read', toggle='sr')
        self.requested['NRDLSSSRMode'] = 7
        sample = self.run_capture()['samples'][0]
        self.assertEqual([(r['key'], r['value']) for r in self.requests if r['op'] == 'set'],
                         [('NRUnifiedDLSSSR', True), ('NRUnifiedDLSSSR', False)])
        self.assertEqual(sample['after']['requested'], self.requested | {'NRUnifiedDLSSSR': True})
        self.assertEqual(sample['restored']['requested'], sample['before']['requested'])

    def test_toggle_rejects_invalid_unified_mode_without_mutation(self):
        self.start('read', toggle='sr')
        self.requested['NRDLSSSRMode'] = True
        with self.assertRaisesRegex(RuntimeError, 'type or value'):
            self.run_capture()
        self.assertFalse(any(r['op'] == 'set' for r in self.requests))

    def test_motion_wrong_business_receipt_restores_the_verified_change(self):
        self.start('read', toggle='motion')
        self.fault = 'toggle-ack'
        with self.assertRaisesRegex(RuntimeError, 'business receipt'):
            self.run_capture()
        self.assertEqual(self.comparison, 'auto')
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_motion_does_not_overwrite_an_external_source(self):
        self.start('read', toggle='motion')
        self.fault = 'comparison-reverted'
        with self.assertRaisesRegex(RuntimeError, 'ownership'):
            self.run_capture()
        self.assertEqual(self.comparison, 'native')
        self.assertEqual([r['source'] for r in self.requests if r.get('action') == 'compare'], ['estimated'])
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_motion_cancellation_blocks_all_remaining_requests_and_marks_restore_incomplete(self):
        self.start('read', toggle='motion')
        self.fault = 'cancel-comparison'
        with self.assertRaisesRegex(TimeoutError, 'cancelled'):
            self.run_capture()
        self.assertEqual(self.requests[-1]['source'], 'estimated')
        result = read(self.out / 'scene-feed.json')
        self.assertFalse(result['complete'])
        self.assertIn('restore_error', result['samples'][0])
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_toggle_json_integer_is_not_a_bool(self):
        self.start('read', toggle='feed')
        self.requested['NRSceneFeed'] = 0
        with self.assertRaisesRegex(RuntimeError, 'type or value'):
            self.run_capture()
        self.assertFalse(any(r['op'] == 'set' for r in self.requests))

    def test_toggle_always_requires_all_guide_and_backend_keys(self):
        self.start('read', toggle='taa')
        del self.requested['NRFrameGenerationInput']
        with self.assertRaisesRegex(RuntimeError, 'complete Scene Feed'):
            self.run_capture()
        self.assertFalse(any(r['op'] == 'set' for r in self.requests))

    def test_toggle_drift_fails_and_restores_only_own_key(self):
        self.start('read', toggle='taa')
        self.fault = 'toggle-drift'
        with self.assertRaisesRegex(RuntimeError, 'NRIndependentFGBackend'):
            self.run_capture()
        self.assertFalse(self.requested['NRSceneFeed'])
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_toggle_wrong_typed_business_receipt_restores_then_fails(self):
        self.start('read', toggle='taa')
        self.fault = 'toggle-ack'
        with self.assertRaisesRegex(RuntimeError, 'business receipt'):
            self.run_capture()
        self.assertFalse(self.requested['NRSceneFeed'])

    def test_toggle_does_not_repeat_lost_mutation(self):
        self.start('read', toggle='taa')
        self.fault = 'toggle-lost'
        with self.assertRaises(OutcomeUnknown):
            self.run_capture()
        self.assertEqual([r['value'] for r in self.requests if r['op'] == 'set'], [True])
        self.assertEqual(self.requests[-1]['query_id'], self.requests[-2]['id'])

    def test_toggle_rejected_setting_never_restored(self):
        self.start('read', toggle='motion')
        self.fault = 'toggle-denied'
        with self.assertRaisesRegex(RuntimeError, 'rejected'):
            self.run_capture()
        self.assertEqual([r['source'] for r in self.requests if r.get('action') == 'compare'], ['estimated'])

    def test_toggle_cannot_overwrite_external_change(self):
        self.start('read', toggle='taa')
        self.fault = 'toggle-reverted'
        with self.assertRaisesRegex(RuntimeError, 'ownership'):
            self.run_capture()
        self.assertEqual([r['value'] for r in self.requests if r['op'] == 'set'], [True])

    def test_toggle_unconfirmed_restore_cannot_complete(self):
        self.start('read', toggle='taa')
        self.fault = 'toggle-ignore-restore'
        with self.assertRaisesRegex(RuntimeError, 'at restored'):
            self.run_capture()
        self.assertIn('restore_error', read(self.out / 'scene-feed.json')['samples'][0])
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_toggle_is_exclusive_and_finite(self):
        for mode, options in [('read', dict(toggle='NRFrameGenerationInput')), ('read', dict(toggle='taa', measure=True)),
                              ('replay', dict(toggle='motion', frames=24)), ('dx11', dict(toggle='taa'))]:
            with self.subTest(mode=mode, options=options), self.assertRaises(ValueError):
                capture.validate_plan(mode, ['static'], options)

    def test_measurement_sees_only_enabled_baseline_and_restores_after_error(self):
        self.start('read', enable_nr=True, measure=True)
        self.stage = 3

        def fail(out, owner, target, meta, client, check, stop):
            self.assertTrue(meta['initial_state']['settings']['NeuralUplift'])
            self.assertEqual(meta['initial_state'], meta['enable_nr']['readback']['state'])
            self.assertFalse(meta['pre_enable_state']['settings']['NeuralUplift'])
            raise RuntimeError('measurement failed')

        with patch('scene_feed_performance.measure', side_effect=fail), self.assertRaisesRegex(RuntimeError, 'measurement failed'):
            self.run_capture()
        self.assertFalse(self.enabled)
        self.assertEqual([r['value'] for r in self.requests if r['op'] == 'set'], [True, False])
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_rejected_enabling_never_starts_measurement_or_toggles_again(self):
        self.start('read', enable_nr=True, measure=True)
        self.fault = 'rejected-set'
        with patch('scene_feed_performance.measure') as measure, self.assertRaisesRegex(RuntimeError, 'rejected'):
            self.run_capture()
        measure.assert_not_called()
        self.assertEqual([r['op'] for r in self.requests], ['status', 'set'])

    def test_wrong_set_acknowledgement_stops_read_and_restores(self):
        self.start('read', enable_nr=True)
        self.fault = 'wrong-ack'
        with self.assertRaisesRegex(RuntimeError, 'receipt does not match'):
            self.run_capture()
        self.assertEqual([r['op'] for r in self.requests], ['status', 'set', 'set', 'status'])
        self.assertFalse(self.enabled)

    def test_lost_arm_only_queries_original_request_id(self):
        self.start()
        self.fault = 'lost-arm'
        with self.assertRaises(OutcomeUnknown):
            self.run_capture()
        self.assertEqual([r.get('action') for r in self.requests], [None, 'read', 'arm', None])
        self.assertEqual(self.requests[-1]['query_id'], self.requests[-2]['id'])
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_failed_capture_keeps_discovery_and_cancels_acknowledged_recorder(self):
        self.start()
        self.fault = 'gpu'
        with self.assertRaisesRegex(RuntimeError, 'readback failed'):
            self.run_capture()
        self.assertEqual(self.requests[-1]['action'], 'cancel')
        result = read(self.out / 'scene-feed.json')
        self.assertFalse(result['complete'])
        self.assertEqual(result['samples'][0]['first_passes'], [dict(shader=1)])

    def test_short_plane_fails_even_when_recorder_says_complete(self):
        self.start()
        self.fault = 'short'
        with self.assertRaisesRegex(RuntimeError, 'Invalid capture payload'):
            self.run_capture()
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_cancellation_stops_continuous_motion_and_never_signals_success(self):
        self.start(samples=['turn'])
        self.fault = 'cancel'
        with self.assertRaisesRegex(TimeoutError, 'cancelled'):
            self.run_capture()
        self.move.assert_called_once()
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_stalled_discovery_does_not_repeat_camera_motion(self):
        self.start(samples=['turn'])
        self.fault = 'stall'
        sample = self.run_capture()['samples'][0]
        self.assertEqual([p['recorded'] for p in sample['progress']], [0, 2])
        self.assertEqual(self.move.call_count, 6)

    def test_lost_foreground_stops_input_and_control_requests(self):
        self.start(samples=['turn'])
        self.fault = 'focus'
        with self.assertRaisesRegex(RuntimeError, 'lost focus'):
            self.run_capture()
        self.move.assert_called_once()
        self.assertEqual(self.requests[-1]['action'], 'arm')
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_witcher_measure_uses_only_the_protected_read_sampler(self):
        self.start('read', game='witcher3', samples=('static', 'turn'), measure=True)
        with patch('scene_feed_performance.measure') as measure:
            result = self.run_capture()
        measure.assert_called_once()
        self.assertEqual(result['plan']['samples'], ['static', 'turn'])
        self.assertEqual([r['op'] for r in self.requests], ['status'])
        self.move.assert_not_called()
        with self.assertRaisesRegex(ValueError, 'graphics API'):
            capture.load_plan(self.out.parents[2] / 'unwrapped-run', 'witcher3')

    def test_witcher_measure_disallows_entry_mutation(self):
        self.start('read', game='witcher3', measure=True, enable_nr=True)
        with self.assertRaisesRegex(ValueError, 'graphics API'):
            self.run_capture()
        self.assertFalse(self.requests)

    def test_the_forest_passive_window_reports_no_gameplay_claim(self):
        self.start('read', game='the-forest', sr_status=True)
        self.fault = 'busy'
        with patch.object(capture.camera_sweep, 'verify_scene') as scene:
            report = self.run_capture()
        self.assertEqual(report['scene_evidence'], 'window_only')
        self.assertEqual(report['scene'], 'window')
        self.assertIn('after_dlss', report['samples'][0])
        scene.assert_not_called()
        self.move.assert_not_called()

    def test_the_forest_warmup_offsets_capture_without_gameplay_claim(self):
        self.start('read', game='the-forest', sr_status=True, warmup_seconds=1)
        report = self.run_capture()
        self.assertEqual(report['scene_evidence'], 'window_only')
        self.assertEqual(report['warmup']['seconds'], 1)
        self.assertLess(report['warmup']['begin_qpc'], report['warmup']['end_qpc'])
        self.assertTrue(report['samples'][0]['complete'])

    def test_the_forest_passive_census_reports_no_gameplay_claim(self):
        self.start('census', game='the-forest')
        report = self.run_capture()
        self.assertEqual(report['scene_evidence'], 'window_only')
        self.assertTrue(report['samples'][0]['census']['analyzer']['verified'])
        self.move.assert_not_called()

    def test_the_forest_rejects_unverified_camera_input(self):
        self.start('read', game='the-forest', samples=('turn',), sr_status=True)
        with self.assertRaisesRegex(ValueError, 'passive'):
            capture.load_plan(self.out, 'the-forest', steam_scene='window')

    def test_re4_window_uses_only_passive_sr_observations(self):
        self.start('read', game='re4-dx12', sr_status=True)
        sample = self.run_capture()['samples'][0]
        self.assertEqual(sample['after_dlss']['ffx'], dict(installed=2, calls=0))
        self.assertEqual(sample['before_dlss']['fsr2'], dict(calls=0, seen_dispatch=0))
        self.move.assert_not_called()

    def test_re4_window_rejects_camera_input(self):
        self.start('read', game='re4-dx12', samples=('turn',), sr_status=True)
        with self.assertRaisesRegex(ValueError, 'Unexpected target'):
            capture.load_plan(self.out, 're4-dx12')
        self.assertEqual(capture.load_plan(self.out, 're4-dx12', steam_scene='checkpoint')['samples'], ['turn'])

    def test_witcher_sr_status_is_read_only_and_belongs_to_the_same_game(self):
        self.start('read', game='witcher3', sr_status=True)
        result = self.run_capture()
        self.assertEqual(result['game_upscaler'], dict(dlss=True, dlss_fg=True, rr=False))
        self.assertEqual(result['scene'], 'smoke')
        sample = result['samples'][0]
        self.assertEqual(sample['before_dlss']['sr']['render_width'], 2560)
        self.assertGreater(sample['after_dlss']['sr']['successes'], sample['before_dlss']['sr']['successes'])
        self.assertIsNone(sample['after_dlss']['reported_preset'])
        self.assertEqual([r['action'] for r in self.requests if 'action' in r], ['read', 'status'] * 2)
        self.move.assert_not_called()

    def test_sr_status_retains_busy_read_and_resamples_only_the_scene(self):
        self.start('read', game='witcher3', sr_status=True)
        self.fault = 'busy'
        sample = self.run_capture()['samples'][0]
        self.assertIsNone(sample['before_busy']['dx12']['sr'])
        self.assertNotIn('nr_stages', sample['before'])
        self.assertNotIn('after_busy', sample)
        self.assertEqual([r['action'] for r in self.requests if 'action' in r],
                         ['read', 'read', 'status', 'read', 'status'])

    def test_sr_status_preserves_missing_snapshots_after_one_retry(self):
        self.start('read', game='witcher3', sr_status=True)
        self.fault = 'always-busy'
        sample = self.run_capture()['samples'][0]
        self.assertIsNone(sample['after_busy']['nr_stages'])
        self.assertIsNone(sample['after']['dx12']['sr'])
        self.assertEqual([r['action'] for r in self.requests if 'action' in r], ['read', 'read', 'status'] * 2)
        self.move.assert_not_called()

    def native_actions(self):
        return [r['action'] for r in self.requests if r['op'] == 'native_ui_alpha_preflight']

    def test_native_view_samples_keep_separate_generations_and_restore_no_settings(self):
        self.start('read', ('static', 'turn'), game='witcher3', sr_status=True, native_view=True)
        result = self.run_capture()
        self.assertEqual(self.native_actions(), ['status', 'arm', 'status', 'stop'] * 2)
        self.assertFalse(any(r['op'] == 'set' for r in self.requests))
        for seq, sample in enumerate(result['samples'], 8):
            probe = sample['native_view']
            self.assertEqual(probe['before']['generation'], seq - 1)
            for label in ('arm', 'status', 'stop'):
                self.assertEqual(probe[label]['generation'], seq)
                self.assertLessEqual(probe[label]['begin_qpc'], probe[label]['end_qpc'])
            self.assertEqual(probe['status']['consumer_calls'], 2)
            self.assertEqual(probe['stop']['events'], 11)
            self.assertFalse(probe['stop']['active'])
            self.assertIn('after_dlss', sample)

    def test_native_view_preserves_automatic_limit(self):
        self.start('read', game='witcher3', sr_status=True, native_view=True)
        self.fault = 'view-limit'
        probe = self.run_capture()['samples'][0]['native_view']
        self.assertEqual(self.native_actions(), ['status', 'arm', 'status'])
        self.assertEqual(probe['status']['reason'], 'consumer_limit')
        self.assertEqual(probe['status']['consumer_calls'], 12)

    def test_native_view_refuses_enabled_nr(self):
        self.start('read', game='witcher3', sr_status=True, native_view=True)
        self.enabled = True
        with self.assertRaisesRegex(RuntimeError, 'NeuralUplift=false'):
            self.run_capture()
        self.assertEqual(self.native_actions(), [])
        self.assertFalse(any(r['op'] == 'set' for r in self.requests))

    def test_native_view_rejects_incompatible_plans(self):
        base = dict(sr_status=True, sampler_sha256=capture.runner.sha(Path(capture.__file__).with_name('scene_feed_performance.py')),
                    native_view=True)
        for extra in (dict(native_view=1), dict(enable_nr_after_entry=True), dict(measure=True),
                      dict(profile_slots=['status'], confirm_restore=False), dict(toggle='sr'), dict(sr_status=False)):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                capture.validate_plan('read', ['static'], base | extra)
        self.start('read', game='stray', sr_status=True, native_view=True)
        with self.assertRaisesRegex(ValueError, 'protected Witcher'):
            self.run_capture()
        self.assertFalse(self.requests)

    def test_native_view_never_takes_over_an_existing_observer(self):
        self.start('read', game='witcher3', sr_status=True, native_view=True)
        self.native.update(active=True, reason='observing')
        with self.assertRaisesRegex(RuntimeError, 'already active'):
            self.run_capture()
        self.assertEqual(self.native_actions(), ['status'])

    def test_native_view_does_not_stop_a_replaced_generation(self):
        self.start('read', game='witcher3', sr_status=True, native_view=True)
        self.fault = 'view-rearmed'
        with self.assertRaisesRegex(RuntimeError, 'generation changed'):
            self.run_capture()
        self.assertEqual(self.native_actions(), ['status', 'arm', 'status'])
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_native_view_lifecycle_change_fails_and_keeps_counts(self):
        self.start('read', game='witcher3', sr_status=True, native_view=True)
        self.fault = 'view-retired'
        with self.assertRaisesRegex(RuntimeError, 'swapchain_lifecycle_changed'):
            self.run_capture()
        self.assertEqual(self.native_actions(), ['status', 'arm', 'status'])
        probe = read(self.out / 'scene-feed.json')['samples'][0]['native_view']
        self.assertEqual(probe['status']['events'], 11)

    def test_native_view_lost_arm_is_not_retried(self):
        self.start('read', game='witcher3', sr_status=True, native_view=True)
        self.fault = 'view-lost'
        with self.assertRaises(OutcomeUnknown):
            self.run_capture()
        self.assertEqual(self.native_actions(), ['status', 'arm'])
        self.assertEqual(self.requests[-1]['query_id'], self.requests[-2]['id'])

    def test_native_view_foreground_loss_blocks_further_requests(self):
        self.start('read', ('turn',), game='witcher3', sr_status=True, native_view=True)
        self.fault = 'focus'
        with self.assertRaisesRegex(RuntimeError, 'lost focus'):
            self.run_capture()
        self.assertEqual(self.native_actions(), ['status', 'arm'])
        self.move.assert_called_once()

    def test_witcher_rejects_wrong_upscaler_process(self):
        self.start('read', game='witcher3', sr_status=True)
        self.save('game-upscaler.json', dict(pid=43, enabled=dict(dlss=True)))
        with self.assertRaisesRegex(ValueError, 'not from the captured game'):
            self.run_capture()
        self.assertFalse(self.requests)

    def test_witcher_rejects_arm_and_replay(self):
        self.start('replay', game='witcher3')
        with self.assertRaisesRegex(ValueError, 'graphics API'):
            capture.load_plan(self.out, 'witcher3')

    def test_profile_steps_wait_for_one_save_per_action_across_both_scene_samples(self):
        actions = ['status', 'switch:1', 'switch:6', 'restore:1', 'restore:2']
        self.start(mode='read', samples=('static', 'turn'), profile_slots=actions)
        data = self.run_capture()
        steps = data['profile_steps']
        self.assertEqual([s['action'] for s in steps], actions)
        self.assertEqual([s['after']['revision'] for s in steps], [8, 9, 10, 11, 11])
        self.assertEqual([s['after']['active'] for s in steps], [2, 1, 6, 6, 6])
        self.assertTrue(steps[1]['after']['lite_effective'])
        self.assertFalse(steps[3]['after']['modified'][0])
        self.assertEqual(steps[-1]['receipt']['status'], 'unchanged')
        self.assertEqual([s['profile_step'] for s in data['samples']], [1, 1, 2, 2, 3, 3, 4, 4, 5, 5])
        for sample in data['samples']:
            self.assertTrue(sample['profile']['saved'] and sample['complete'])
            self.assertEqual(sample['profile'], steps[sample['profile_step'] - 1]['after'])
            self.assertIn('outputs', sample['after'])
            self.assertIn('settings', sample['configuration'])
        self.assertEqual([r['slot'] for r in self.requests if 'slot' in r], [1, 6, 1, 1, 2])
        self.assertFalse(any(r['op'] == 'set' for r in self.requests))

    def test_review_saves_only_an_explicit_isolated_slot_sample(self):
        self.start(mode='read', profile_slots=['status'], slot_images=True)
        def snapshot(owner, image, *, activate):
            self.assertEqual(owner['pid'], 42)
            self.assertFalse(activate)
            image.write_bytes(b'synthetic-image')
            return dict(width=1280, height=720)
        with patch.object(capture.desktop, 'capture', side_effect=snapshot) as review:
            sample, = self.run_capture()['samples']
        review.assert_called_once()
        image = self.out / capture.runner.output_lifecycle.CAPTURE_REVIEW / '01-static-slot.png'
        self.assertEqual(sample['slot_image']['sha256'], capture.runner.sha(image))
        with self.assertRaises(ValueError):
            capture.validate_plan('read', ['static'], dict(slot_images=True))

    def test_slot_accompanies_read_only_sr_without_inventing_output(self):
        self.start(mode='read', profile_slots=['switch:1'], sr_status=True)
        sample, = self.run_capture()['samples']
        config = sample['configuration']
        self.assertNotIn('slot_image', sample)
        self.assertEqual((config['presents'], config['successful_source_frames']), (121, 61))
        self.assertFalse(config['independent_fg']['fresh'])
        self.assertIsNone(config['streamline'])
        self.assertFalse(config['output_framerate']['available'])
        self.assertEqual(sample['profile']['active'], 1)
        self.assertFalse(any('spatial' in r for r in self.requests))
        self.assertNotIn('vulkan', sample['after_dlss'])
        self.assertEqual(sample['before_dlss']['sr']['token'], sample['after_dlss']['sr']['token'])
        self.assertGreater(sample['after_dlss']['sr']['successes'], sample['before_dlss']['sr']['successes'])
        with self.assertRaisesRegex(ValueError, 'changed helper'):
            capture.validate_plan('read', ['static'], dict(profile_slots=['status'], confirm_restore=False,
                                                          sr_status=True, sampler_sha256='0' * 64))

    def test_bg3_external_profile_binds_the_continue_save_and_loaded_addon(self):
        self.start(game='bg3-vulkan', mode='read', profile_slots=['status', 'switch:1'], sr_status=True)
        target = read(self.out / 'target.json')
        addon = self.base / 'fixture' / 'renodx-dlss5.addon64'
        target.update(steam_scene='continue-save', save_sha256='a' * 64, external_addon_path=str(addon))
        self.save('target.json', target)
        self.save('source-manifest.json', dict(target_sha256=capture.runner.sha(self.out / 'target.json')))
        scene = dict(scene='continue-save', identity=self.owner, save_sha256='a' * 64)
        self.save('scene.json', scene)
        with self.assertRaisesRegex(RuntimeError, 'loaded add-on'):
            capture.verify_profile_scope(self.out, self.owner, target)
        self.save('loaded-module.json', dict(pid=42, path=str(addon), sha256=target['addon_sha256']))
        self.save('scene.json', dict(scene, save_sha256='b' * 64))
        with self.assertRaisesRegex(RuntimeError, 'BG3 Continue'):
            capture.verify_profile_scope(self.out, self.owner, target)
        self.save('scene.json', scene)
        meta = self.run_capture()
        first, lite = meta['samples']
        self.assertEqual([first['profile']['active'], lite['profile']['active']], [2, 1])
        self.assertEqual([r.get('spatial') for r in self.requests if r['op'] == 'status'], [True] * 3)
        for state in (meta['initial_state'], first['configuration'], lite['configuration']):
            self.assertEqual(state['vulkan_stage_execution']['present_write_submitted'], 19)
            self.assertEqual(state['vulkan_stage_execution']['attachment_depth'],
                             [dict(output_generation=3, sdk_silence_remaining=120)])
            self.assertEqual(state['vulkan_mixed_association']['attempts'], 4)
            self.assertFalse(state['vulkan_nr_gpu']['completion']['current'])
            self.assertFalse(state['stages'][0]['completion']['current'])
        for item in (first, lite):
            for edge in ('before_dlss', 'after_dlss'):
                vk = item[edge]['vulkan']
                self.assertEqual(vk['vk_rejections']['sites'][0]['tracked_layout'], 6)
                self.assertFalse(vk['present_sr']['depth'])
                self.assertEqual(vk['marker']['nr_depth'], 0)

    def test_bg3_profile_rejects_other_actions(self):
        self.start(game='bg3-vulkan', mode='read', profile_slots=['switch:1'], sr_status=True)
        with self.assertRaisesRegex(ValueError, 'Unexpected target game'):
            capture.load_plan(self.out, 'bg3-vulkan')

    def test_profile_steps_bind_the_runner_child_through_a_venv_redirector(self):
        self.start(mode='read', profile_slots=['switch:1'])
        target = read(self.out / 'target.json')
        script = read(self.out / 'automatic-capture-process.json')
        parent = capture.os.getpid()
        child = parent + 1
        redirector = dict(ProcessId=child, ParentProcessId=parent, ExecutablePath=sys.executable)
        with patch.object(capture.os, 'getppid', return_value=child), \
                patch.object(capture.runner, 'query_processes', return_value=[redirector]):
            # A valid parent alone cannot authorize a different capture PID.
            with self.assertRaisesRegex(RuntimeError, 'identity'):
                capture.verify_profile_scope(self.out, self.owner, target)
            self.save('automatic-capture-process.json', dict(script, pid=child))
            capture.verify_profile_scope(self.out, self.owner, target)
            for key, value in [('ParentProcessId', parent + 2), ('ExecutablePath', 'other.exe')]:
                with self.subTest(key=key), patch.dict(redirector, {key: value}), self.assertRaisesRegex(RuntimeError, 'identity'):
                    capture.verify_profile_scope(self.out, self.owner, target)

    def test_profile_steps_require_runner_directory_owner_and_loaded_process(self):
        self.start(mode='read', profile_slots=['switch:1'])
        target = read(self.out / 'target.json')
        for key, value in [('plan_sha256', '0' * 64), ('volume', None), ('file_id', 0)]:
            forged = dict(target, profile_slot_scope=dict(target['profile_slot_scope'], **{key: value}))
            self.save('target.json', forged)
            self.save('source-manifest.json', dict(target_sha256=capture.runner.sha(self.out / 'target.json')))
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                capture.verify_profile_scope(self.out, self.owner, forged)
        self.save('target.json', target)
        self.save('source-manifest.json', dict(target_sha256=capture.runner.sha(self.out / 'target.json')))
        for filename in ('loaded-module.json', 'automatic-capture-process.json'):
            evidence = read(self.out / filename)
            self.save(filename, dict(evidence, pid=0))
            with self.subTest(filename=filename), self.assertRaises(RuntimeError):
                capture.verify_profile_scope(self.out, self.owner, target)
            self.save(filename, evidence)
        target.pop('profile_slot_scope')
        self.save('target.json', target)
        self.save('source-manifest.json', dict(target_sha256=capture.runner.sha(self.out / 'target.json')))
        with self.assertRaisesRegex(RuntimeError, 'sealed'):
            self.run_capture()
        self.assertFalse(any('slot' in r for r in self.requests))

    def test_profile_steps_reject_nonisolated_dev_before_mutation(self):
        self.start(mode='read', profile_slots=['switch:1'])
        self.fault = 'profile-outside'
        with self.assertRaisesRegex(RuntimeError, 'not isolated'):
            self.run_capture()
        self.assertFalse(any('slot' in r for r in self.requests))

    def test_profile_restore_cancellation_between_proposal_and_confirmation(self):
        self.start(mode='read', profile_slots=['restore:1'])
        self.fault = 'profile-proposal'
        with self.assertRaises((TimeoutError, OutcomeUnknown)):
            self.run_capture()
        self.assertFalse(any('confirm' in r for r in self.requests))
        self.assertTrue(self.profile['modified'][0])

    def test_profile_save_cancellation_stops_remaining_mutations(self):
        self.start(mode='read', profile_slots=['switch:1', 'switch:2'])
        self.fault = 'profile-cancel'
        with self.assertRaises(TimeoutError):
            self.run_capture()
        self.assertEqual([r['slot'] for r in self.requests if 'slot' in r], [1])
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_profile_lost_receipt_never_repeats_a_request(self):
        self.start(mode='read', profile_slots=['switch:1'])
        self.fault = 'profile-lost'
        with self.assertRaises(OutcomeUnknown):
            self.run_capture()
        self.assertEqual([r['slot'] for r in self.requests if 'slot' in r], [1])

    def test_profile_stale_save_cannot_start_sample(self):
        self.start(mode='read', profile_slots=['switch:1'])
        self.fault = 'profile-stale'
        with self.assertRaisesRegex(RuntimeError, 'saved revision'):
            self.run_capture()
        self.assertFalse(any(r['op'] == 'scene_feed' for r in self.requests))

    def test_profile_drift_cannot_complete_sample(self):
        self.start(mode='read', profile_slots=['switch:1'])
        self.fault = 'profile-drift'
        with self.assertRaisesRegex(RuntimeError, 'changed during'):
            self.run_capture()
        self.assertFalse(capture.runner.capture_complete(self.out, 42))

    def test_profile_actions_validate_confirmation_and_exclusive_mode(self):
        for actions, confirm in [([], False), (['switch:0'], False), (['switch:7'], False), (['status'], True),
                                 (['restore:1'], False), (['restore:4'], True), (['restore:2'], 1)]:
            with self.subTest(actions=actions, confirm=confirm), self.assertRaises(ValueError):
                capture.validate_plan('read', ['static'], dict(profile_slots=actions, confirm_restore=confirm))
        for extra in ({'toggle': 'motion'}, {'enable_nr_after_entry': True}, {'measure': True}):
            with self.assertRaises(ValueError):
                capture.validate_plan('read', ['static'], dict(profile_slots=['switch:3'], confirm_restore=False, **extra))

    def test_plan_must_match_output_and_game(self):
        self.start()
        with self.assertRaisesRegex(ValueError, 'graphics API'):
            capture.load_plan(self.out, 'bridge-curse-dx12')
        (self.out.parent / 'scene-feed-plan.json').write_text('{}')
        with self.assertRaisesRegex(ValueError, 'original Scene Feed plan'):
            capture.load_plan(self.out, 'stray')

    def test_invalid_client_options_never_reach_transport(self):
        client = Client(42, '55', transport=self, identity_probe=lambda _pid: '55')
        for params in (dict(frames=33), dict(frames=True), dict(shader=-1), dict(shader=2**32),
                       dict(crop_width=0, crop_height=1), dict(crop_width=17), dict(crop_width=4, crop_height=False)):
            with self.subTest(params=params), self.assertRaises(ValueError):
                client.scene_feed('arm', **(dict(output_directory='test', frames=8) | params))
        for params in (dict(frames=4), dict(frames=51), dict(shader=0), dict(crop_width=1), dict(source='auto')):
            with self.subTest(params=params), self.assertRaises(ValueError):
                client.scene_feed('census_arm', **(dict(output_directory='test', frames=3) | params))
        for action in ('status', 'read', 'cancel', 'census_status', 'census_cancel', 'unknown'):
            with self.assertRaises(ValueError):
                client.scene_feed(action, shader=0)
        self.assertEqual(self.requests, [])


if __name__ == '__main__':
    unittest.main()
