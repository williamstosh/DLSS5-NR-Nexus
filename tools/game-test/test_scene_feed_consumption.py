"""CPU-only Scene Feed boundary fixtures and disclosure checks."""
from copy import deepcopy
import json
from pathlib import Path
import unittest
from unittest.mock import patch

import scene_feed_comparison as compare
from scene_feed_consumption import extract


def fixture():
    sample = dict(name='01-static', complete=True, start=13, end=30)
    for side, tick, seq, count in [('before', 10, 4, 20), ('after', 31, 9, 25)]:
        stage = dict(accepted=count, released=False, guides_accepted=True, motion='game', depth='game',
                     sequence=seq * 2, observed_ns=(tick - 1) * 10**6)
        output = dict(generation=1, epoch=2, width=2560, height=1440, sequence=seq,
                      observed_ns=stage['observed_ns'], motion_source='nvof', depth_source='plane',
                      demand=dict(nr=True, sr=True, fg=False), consumers=dict(
                          nr=dict(count=count, recent=True, sequence=seq, motion='amd', depth='game'),
                          sr=dict(count=3, recent=False, sequence=1, motion='nvof', depth='plane'),
                          fg=dict(count=0, recent=False, sequence=0)))
        sample[side] = dict(schema='scene-feed/1', version='v2.4.0-dev.1', outputs=[output], comparison='auto',
                            nr_stages=dict(Present=stage, Upscaled=dict(accepted=0)), requested={'private': 'secret'})
        sample[side + '_evidence'] = dict(read_qpc=tick)
        sample[side + '_dlss'] = dict(available=True, begin_qpc=tick + 1, end_qpc=tick + 2, sr=dict(
            active=True, pending=False, token=17, source='FSR', api='DX11', render_confirmed=True,
            render_width=1280, render_height=720, output_width=2560, output_height=1440,
            evaluations=count, successes=count, ngx_preset=11))
    return dict(complete=True, qpc_frequency=1000, identity=dict(path='private-path'),
                plan=dict(mode='read', options=dict(measure=True), samples=['static']), samples=[sample])


class ConsumptionTests(unittest.TestCase):
    def setUp(self):
        self.raw = fixture()
        self.sample = self.raw['samples'][0]
        self.end = self.sample['after']
        self.output = self.end['outputs'][0]

    def window(self):
        return extract(self.raw)['windows'][0]

    def test_independent_stage_and_output_clocks_and_sr_entry(self):
        result = self.window()
        self.assertEqual(result['stages']['Present']['last']['sequence'], 18)
        self.assertEqual(result['stages']['Render']['status'], 'unavailable')
        self.assertEqual(result['stages']['Upscaled']['status'], 'not_observed')
        rows = result['outputs'][0]['consumers']
        self.assertEqual((rows['nr']['delta'], rows['nr']['last']['motion']), (5, 'amd'))
        self.assertEqual(rows['sr'], dict(status='stale', delta=0))
        self.assertEqual(rows['fg']['status'], 'no_demand')
        sr = result['sr_feature']
        self.assertEqual((sr['delta'], sr['last']['entry'], sr['last']['render']), (5, 'FSR', [1280, 720]))
        self.assertNotIn('private', json.dumps(result))
        self.assertNotIn('secret', json.dumps(result))

    def test_pass_counts_and_current_group_bindings_are_separate(self):
        before = self.sample['before']['nr_stages']['Present']
        after = self.end['nr_stages']['Present']
        before.update(source_generation=1, group=10, passes=[
            {'pass': 1, 'accepted': 10}, {'pass': 2, 'accepted': 10}])
        after.update(source_generation=1, group=13, passes=[
            dict(before['passes'][0], accepted=12, sequence=17, observed_ns=29*10**6, succeeded=True,
                 guides_accepted=True, motion='discovered', depth='game'),
            dict(before['passes'][1], accepted=13, sequence=18, observed_ns=30*10**6, succeeded=True,
                 guides_accepted=True, motion='game', depth='game')])
        after['pass'] = 2
        stage = self.window()['stages']['Present']
        self.assertEqual([(p['delta'], p['last']['motion']) for p in stage['passes']], [(2, 'discovered'), (3, 'game')])
        for change in (dict(succeeded=False), dict(observed_ns=1), dict(sequence=8)):
            with patch.dict(after['passes'][0], change):
                self.assertNotIn('last', self.window()['stages']['Present']['passes'][0])
        for change in (dict(source_generation=2), dict(group=10), dict(passes=after['passes'][:1])):
            with patch.dict(after, change):
                self.assertNotIn('passes', self.window()['stages']['Present'])

    def test_nr_plan_requires_a_same_frame_receipt(self):
        self.output.update(motion_source='none', depth_source='none', estimate_motion=True)
        actual = self.output['consumers']['nr']
        for motion, depth, mv, z in [('game', 'game', 'mismatch', 'mismatch'), ('nvof', 'plane', 'estimated', 'fallback')]:
            actual.update(motion=motion, depth=depth)
            plan = self.window()['outputs'][0]['consumers']['nr']['plan']
            self.assertEqual((plan['motion_comparison'], plan['depth_comparison']), (mv, z))
        self.output.update(motion_source='discovered', depth_source='game')
        actual.update(motion='discovered', depth='game')
        self.assertEqual(self.window()['outputs'][0]['consumers']['nr']['plan']['motion_comparison'], 'match')
        actual['sequence'] -= 1
        self.assertEqual(self.window()['outputs'][0]['consumers']['nr']['plan_status'], 'different_frame')
        actual['recent'] = False
        self.assertNotIn('plan', self.window()['outputs'][0]['consumers']['nr'])

    def test_ordered_reader_is_not_an_nr_or_sr_success(self):
        reader = dict(in_window=True, single_sr=True, reader=True, forwarded=True, ordered_scene=True,
                      same_queue=False, game_waited=True, same_sequence=True, sequence=9, picked=True,
                      reason='selected', candidate=11, selected=11, ordered_capture=11, sr_sequence=8,
                      writes=1, submitted_writes=1)
        window = dict(fresh=True, sequence=9, generation=1, output=[2560, 1440], exact=False, control_token=0,
                      present_work=dict(nr_reader=reader))
        self.end['dx12'] = dict(sr=dict(windows=[window]))
        self.output['consumers']['nr']['recent'] = False
        report = self.window()['outputs'][0]
        self.assertEqual(report['nr_reader_edges'], [None, 'game_waited'])
        self.assertNotIn('last', report['consumers']['nr'])
        with patch.dict(reader, dict(single_view_submit=True, same_queue=True, game_waited=False,
                                     ordered_scene=False, ordered_capture=0, writes=0, submitted_writes=0)):
            row = self.window()['outputs'][0]
            self.assertEqual(row['nr_reader_edges'], [None, 'single_view_submit'])
            self.assertNotIn('last', row['consumers']['nr'])
            for change in (dict(single_view_submit=False), dict(same_queue=False), dict(ordered_scene=True),
                           dict(submitted_writes=1), dict(submitted_writes=False), dict(ordered_capture=11),
                           dict(candidate=12), dict(single_sr=False), dict(forwarded=False)):
                with self.subTest(edit=change), patch.dict(reader, change):
                    self.assertEqual(self.window()['outputs'][0]['nr_reader_edges'][1], 'unverified')
        with patch.dict(reader, dict(sdk_snapshot=True, ordered_scene=False, ordered_capture=0, single_view_submit=False)):
            self.assertEqual(self.window()['outputs'][0]['nr_reader_edges'][1], 'sdk_game_waited')
            with patch.dict(reader, dict(single_view_submit=True, same_queue=True, game_waited=False, writes=2)):
                row = self.window()['outputs'][0]
                self.assertEqual(row['nr_reader_edges'][1], 'sdk_same_queue')
                self.assertNotIn('last', row['consumers']['nr'])
            with patch.dict(reader, dict(single_sr=False)):
                self.assertEqual(self.window()['outputs'][0]['nr_reader_edges'][1], 'sdk_game_waited')
            for change in (dict(game_waited=False), dict(single_view_submit=True), dict(forwarded=False),
                           dict(candidate=12), dict(same_queue=0), dict(ordered_scene=1)):
                with self.subTest(edit=change), patch.dict(reader, change):
                    self.assertEqual(self.window()['outputs'][0]['nr_reader_edges'][1], 'unverified')
        for change in (dict(sequence=8), dict(same_sequence=False), dict(submitted_writes=2),
                       dict(ordered_capture=4), dict(game_waited=False), dict(reason='private')):
            with patch.dict(reader, change):
                row = self.window()['outputs'][0]
                self.assertNotIn('private', json.dumps(row))
                self.assertIn(row['nr_reader_edges'][1], ('stale', 'unverified'))

    def test_busy_released_stale_and_no_guides_do_not_report_sources(self):
        target = self.end['nr_stages']['Present']
        for edit in (dict(released=True), dict(observed_ns=4), dict(sequence=8), dict(accepted=19)):
            with self.subTest(edit=edit), patch.dict(target, edit):
                self.assertNotIn('last', self.window()['stages']['Present'])
        target['guides_accepted'] = False
        self.assertNotIn('motion', self.window()['stages']['Present']['last'])
        self.end['nr_stages'] = None
        self.assertEqual(self.window()['stages']['Present']['status'], 'busy')

    def test_no_counts_across_output_identity_or_clock_change(self):
        for edit in (dict(generation=2), dict(epoch=4), dict(sequence=3), dict(observed_ns=80_000_000),
                     dict(width=111), dict(sequence=True)):
            with self.subTest(edit=edit), patch.dict(self.output, edit):
                self.assertNotIn('consumers', self.window()['outputs'][0])
        self.end['outputs'].append(deepcopy(self.output))
        self.assertEqual(self.window()['outputs'][0]['status'], 'ambiguous_output')

    def test_consumer_receipt_required_even_when_source_available_or_requested(self):
        self.output.update(motion_available=True, depth_available=True)
        target = self.output['consumers']['nr']
        for edit in (dict(count=0), dict(sequence=4), dict(sequence=10), dict(recent=False), dict(count=True)):
            with self.subTest(edit=edit), patch.dict(target, edit):
                row = self.window()['outputs'][0]['consumers']['nr']
                self.assertNotIn('delta', row)
                self.assertNotIn('last', row)
        target['motion'] = 'private-path'
        self.end['comparison'] = 'estimated'
        result = self.window()
        row = result['outputs'][0]['consumers']['nr']
        self.assertEqual((result['controls'], row['last']['motion']), ('changed', 'unknown'))
        self.assertTrue(row['source_edges_differ'])
        self.assertNotIn('private-path', json.dumps(result))

    def test_feature_recreation_entry_change_and_unconfirmed_dimensions(self):
        target = self.sample['after_dlss']['sr']
        for edit in (dict(token=18), dict(api='DX12'), dict(source='XeSS'), dict(ngx_preset=13),
                     dict(pending=True), dict(active=False), dict(output_width=512), dict(successes=30)):
            with self.subTest(edit=edit), patch.dict(target, edit):
                self.assertNotIn('delta', self.window()['sr_feature'])
        target['render_confirmed'] = False
        self.assertNotIn('render', self.window()['sr_feature']['last'])

    def test_fg_is_bound_to_its_output_and_only_the_last_source_is_reported(self):
        for side, count, value in [('before', 1, 'game'), ('after', 4, 'nvof')]:
            outputs = self.sample[side]['outputs']
            row = deepcopy(outputs[0])
            row['generation'] = 8
            row['demand']['fg'] = True
            row['consumers']['fg'].update(count=count, recent=True, sequence=row['sequence'], motion=value, depth='plane')
            outputs.insert(0 if side == 'before' else 1, row)
        one, eight = self.window()['outputs']
        self.assertEqual(one['consumers']['fg']['status'], 'no_demand')
        fg = eight['consumers']['fg']
        self.assertEqual((fg['delta'], fg['last']['motion']), (3, 'nvof'))
        self.assertTrue(fg['source_edges_differ'])
        self.assertNotIn('motion', fg)

    def test_toggle_has_two_read_intervals_and_no_inferred_sr_feature(self):
        self.raw['plan']['options'] = dict(toggle='motion')
        for side, tick in [('before', 10), ('after', 31)]:
            del self.sample[side + '_dlss']
            self.sample[side + '_evidence']['end_qpc'] = tick + 1
        self.sample['restored'] = deepcopy(self.end)
        self.sample['restored_evidence'] = dict(read_qpc=40, end_qpc=41)
        self.end['comparison'] = 'estimated'
        first, last = extract(self.raw)['windows']
        self.assertEqual(first['sr_feature']['status'], 'unavailable')
        self.assertEqual(last['edges'], ['after', 'restored'])
        self.assertEqual(last['controls'], 'changed')
        self.assertEqual(last['stages']['Present']['status'], 'stale')

    def test_short_read_pairs_journal_by_id_and_rejects_missing_clocks(self):
        self.raw['plan']['options'] = {}
        for side in ('before', 'after'):
            del self.sample[side + '_dlss']
            del self.sample[side + '_evidence']
        self.assertEqual(self.window()['stages']['Present']['status'], 'missing_clock')
        self.raw['commands'] = []
        for tick in (10, 31):
            self.raw['commands'].extend([dict(kind='dev_control_request', qpc=tick,
                request=dict(op='scene_feed', action='read', id=str(tick))),
                dict(kind='dev_control_receipt', qpc=tick + 1, id=str(tick), ok=True)])
        self.assertEqual(self.window()['stages']['Present']['delta'], 5)
        self.raw['commands'][-1]['id'] = 'different'
        self.assertEqual(self.window()['outputs'][0]['status'], 'missing_clock')

    def test_multi_slot_reads_repeat_the_sequence_without_crossing_a_switch(self):
        self.raw['plan'].update(samples=['static', 'turn'], options=dict(
            profile_slots=['status', 'switch:1'], confirm_restore=False))
        self.raw.update(profile_steps=[], samples=[], commands=[])
        for i, action in enumerate(self.raw['plan']['options']['profile_slots']):
            state = dict(active=2 - i, revision=2 + i, serial=i, modified=[False] * 3, saved=True, loaded=True,
                         isolated=True, dirty=False, pending=False, save_failed=False, private='secret')
            self.raw['profile_steps'].append(dict(action=action, after=state, begin_qpc=80*i+1, end_qpc=80*i+2))
            for n, motion in enumerate(('static', 'turn')):
                index = i*2 + n
                t = index*40
                sample = deepcopy(self.sample)
                for side, tick in [('before', t+10), ('after', t+31)]:
                    del sample[side + '_dlss']
                    self.raw['commands'].extend([dict(kind='dev_control_request', qpc=tick,
                        request=dict(op='scene_feed', action='read', id=str(tick))),
                        dict(kind='dev_control_receipt', qpc=tick+1, id=str(tick), ok=True)])
                sample.update(name=f'{index + 1:02}-{motion}', profile=state.copy(), profile_step=i+1,
                              begin_qpc=t+3, end_qpc=t+39)
                self.raw['samples'].append(sample)
        windows = extract(self.raw)['windows']
        self.assertEqual([row['profile']['slot'] for row in windows], [2, 2, 1, 1])
        self.assertNotIn('secret', json.dumps(windows))
        first = self.raw['samples'][0]
        first['before_busy'] = dict(outputs=[], nr_stages=None, dx12=dict(sr=None))
        self.raw['plan']['options']['sr_status'] = True
        self.raw['commands'][:0] = [dict(kind='dev_control_request', qpc=6,
            request=dict(op='scene_feed', action='read', id='busy')),
            dict(kind='dev_control_receipt', qpc=7, id='busy', ok=True)]
        self.assertEqual(extract(self.raw)['windows'], windows)
        for bad in (dict(profile_step=1), dict(begin_qpc=1), dict(profile=dict(state, revision=4)),
                    dict(profile=dict(state, isolated=False)), dict(end_qpc=121)):
            with self.subTest(bad=bad), patch.dict(self.raw['samples'][3], bad), self.assertRaises(ValueError):
                extract(self.raw)

    def test_mismatched_boundaries_or_protection_do_not_pass(self):
        self.sample['end'] = 32
        with self.assertRaises(ValueError):
            self.window()
        with patch.object(Path, 'glob', return_value=[Path('fixture')]), patch.object(compare, 'read', return_value={}), \
                patch.object(compare, 'verify_restore', side_effect=ValueError('private path')):
            report = compare.consumption([Path('private')])
        self.assertEqual(report['trials'], [])
        self.assertEqual(len(report['rejected']), 1)
        self.assertNotIn('private', json.dumps(report))


class NativeStatusTests(unittest.TestCase):
    @staticmethod
    def capture(rr=False, probe=None, measure=False):
        raw = fixture()
        raw['plan']['options'] = {'measure': True} if measure else {'sr_status': True}
        raw.update(game_upscaler={'rr': rr, 'dlss_fg': True}, initial_state={'version': 'v2.4.0-dev.1'}, commands=[])
        sample = raw['samples'][0]

        def call(op, action, qpc):
            raw['commands'].extend([dict(kind='dev_control_request', qpc=qpc,
                                         request=dict(id=str(qpc), op=op, action=action)),
                                    dict(kind='dev_control_receipt', id=str(qpc), qpc=qpc+1, ok=True,
                                         status='complete' if op == 'scene_feed' else 'observed')])

        call('status', None, 1)
        for side, tick in [('before', 10), ('after', 31)]:
            if side == 'after' and probe:
                raw['plan']['options']['native_view'] = True
                raw['initial_state']['settings'] = dict(NeuralUplift=False)
                call('status', None, 14)
                rows = [('before', 'idle', 0, 0), ('arm', 'observing', 0, 0)]
                if probe == 'stopped':
                    rows.extend([('status', 'observing', 3, 1), ('stop', probe, 5, 2)])
                else:
                    rows.append(('status', probe, 256 if probe == 'event_limit' else 20, 12))
                sample['native_view'] = {}
                for n, (label, reason, events, calls) in enumerate(rows):
                    start = 16 + 2 * n
                    call('native_ui_alpha_preflight', 'status' if not n else label, start)
                    raw['commands'][-1]['reason'] = reason
                    sample['native_view'][label] = dict(begin_qpc=start, end_qpc=start+1, id=str(start), ok=True,
                        status='observed', active=reason == 'observing', generation=int(n > 0), reason=reason,
                        events=events, consumer_calls=calls)
            if measure:
                sample.update(start=17, end=28)
                sample[side + '_evidence'].update(read_qpc=tick - 2, scene_reads=2, nr_stages_available=True)
                call('scene_feed', 'read', tick - 2)
            call('scene_feed', 'read', tick)
            if measure:
                call('status', None, tick + 2)
                call('sr_output_marker', 'status', tick + 4)
                raw['commands'][-1].update(ok=False, status='rejected', reason='runtime_busy')
            call('sr_output_marker', 'status', tick + (6 if measure else 2))
            raw['commands'][-1]['reason'] = 'sr_status'
            feed, marker = sample[side], sample[side + '_dlss']
            if probe:
                feed['outputs'][0]['demand']['nr'] = False
            marker.update(begin_qpc=tick + 2, end_qpc=tick + 3, settings=dict(NRDLSSSRPreset=100, NRUnifiedDLSSSR=True),
                          driver=dict(available=True, failed=False, ambiguous=False, evaluated=True, preset=13))
            if measure:
                marker.update(begin_qpc=tick + 4, end_qpc=tick + 7)
            marker['sr'].update(source='DLSS', api='DX12', create_preset=11, ngx_preset=-1,
                                active=not rr, requested=dict(enabled=True, preset=100))
            feed['requested'].update(NRIndependentFG=0, NRUnifiedDLSSSR=True)
            count = marker['sr']['successes']
            time_ns = (tick - 1) * 10**6
            status = dict(generation=1, sequence=feed['outputs'][0]['sequence'], native_token=0 if rr else 17,
                          rr_generation=12 if rr else 0, owner_match=True, current=False, exact=False, fresh=True,
                          game_sr=False, last_call=True, control_token=0, returned_ns=time_ns, present_ns=time_ns,
                          path='Last Ray Reconstruction call' if rr else 'Last DLSS SR call',
                          render=[1280, 720], output=[2560, 1440])
            feed['dx12'] = dict(sr=dict(sampled_ns=tick*10**6, windows=[status],
                sl=dict(sr_ok=0 if rr else count, rr_ok=count if rr else 0),
                route=dict(routed=count, device_only=count),
                ngx=dict(last_token=17, successes=0 if rr else count, rr_successes=count if rr else 0, last_success_ns=time_ns),
                rr=dict(size_valid=True, render=[1280, 720], declared_output=[2560, 1440], generation=12,
                        last_success_ns=time_ns, routed=count, device_only=count)))
        return raw

    def native(self, raw):
        return extract(raw, native_settings={'NRDLSSSRPreset': 100})['windows'][0]['native_call']

    def test_measurement_binds_last_read_status_and_marker_retries(self):
        raw = self.capture(measure=True)
        self.assertEqual(self.native(raw)['process_success_delta'], 5)
        sample, = raw['samples']
        journal = raw['commands']
        for item, change in ((sample['before_evidence'], dict(scene_reads=1)),
                             (sample['before_evidence'], dict(read_qpc=9)),
                             (sample['before']['dx12']['sr'], dict(sampled_ns=8_000_000)),
                             (journal[6]['request'], dict(op='other')), (journal[7], dict(ok=False)),
                             (journal[9], dict(reason='unknown')), (journal[11], dict(id='other')),
                             (sample['before_dlss'], dict(end_qpc=16))):
            with self.subTest(change=change), patch.dict(item, change), self.assertRaises(ValueError):
                self.native(raw)

    def test_last_call_counts_and_separate_model_sources(self):
        result = self.native(self.capture())
        self.assertEqual(result['model'], dict(configured='Recommended', create_hint='K', ngx=None,
                                               driver='M', driver_preset=13, driver_scope='nvapi_process'))
        self.assertEqual(result['ratio_percent'], [50, 50])
        self.assertFalse(result['backbuffer_confirmed'] or result['controllable'])
        self.assertEqual(result['scope'], 'last_call')
        self.assertNotIn('private', json.dumps(result))
        ray = self.native(self.capture(rr=True))
        self.assertIsNone(ray['model'])
        self.assertEqual((ray['kind'], ray['process_success_delta']), ('RR', 5))

    def test_rr_routes_are_process_counts_only(self):
        raw = self.capture(rr=True)
        first, last = (raw['samples'][0][side]['dx12']['sr'] for side in ('before', 'after'))
        for edge in (first, last):
            edge['rr'].update(exact=0, failures=0)
            edge['sl']['rr_failed'] = 0
        for exact in (0, 2, 5):
            last['rr'].update(exact=exact, device_only=last['rr']['routed'] - exact)
            row, = extract(raw, native_settings={})['windows']
            self.assertEqual(row['rr_process'], dict(ngx_successes=5, sl_successes=5, ngx_failures=0,
                                                      sl_failures=0, routed=5, exact=exact, device_only=5-exact))
            self.assertIsNone(row['native_call']['instance_success_delta'])
            self.assertFalse(row['native_call']['backbuffer_confirmed'] or row['native_call']['controllable'])
        for target, change in ((last['rr'], dict(exact=4)), (last['windows'][0], dict(exact=True)),
                               (first['rr'], dict(failures=1)), (last['sl'], dict(rr_ok=0))):
            with patch.dict(target, change), self.assertRaises(ValueError):
                self.native(raw)
        for edge in (first, last):
            del edge['sl']['rr_failed']
        with self.assertRaises(ValueError):
            self.native(raw)

    def test_rr_failure_rejects_the_trial_but_keeps_process_counts(self):
        raw = self.capture(rr=True)
        first, last = (raw['samples'][0][side]['dx12']['sr'] for side in ('before', 'after'))
        for edge in (first, last):
            edge['rr'].update(exact=0, failures=0)
            edge['sl']['rr_failed'] = 0
        for section, key, label in [('rr', 'failures', 'ngx_failures'), ('sl', 'rr_failed', 'sl_failures')]:
            with patch.dict(last[section], {key: 1}), patch.object(Path, 'exists', return_value=False), \
                    patch.object(compare, 'witcher_capture', return_value=(raw, {})):
                report = compare.consumption([Path('private')])
            self.assertFalse(report['trials'])
            rejected, = report['rejected']
            self.assertEqual(rejected['reason'], 'rr_failed')
            row, = rejected['observations']
            self.assertEqual(row['rr_process'][label], 1)
            self.assertNotIn('native_call', row)
            self.assertNotIn('present_work', row)

    def test_busy_retry_uses_only_the_second_read_for_native_or_regular_sr(self):
        raw = self.capture()
        sample, = raw['samples']
        for side, index, tick in (('after', 6, 26), ('before', 2, 5)):
            sample[side + '_busy'] = dict(outputs=[], nr_stages=None, dx12=dict(sr=None))
            pair = deepcopy(raw['commands'][index:index + 2])
            pair[0]['request']['id'] = pair[1]['id'] = str(tick)
            pair[0]['qpc'], pair[1]['qpc'] = tick, tick + 1
            raw['commands'][index:index] = pair
        for settings in (None, {}):
            row, = extract(raw, native_settings=settings)['windows']
            self.assertEqual(row['stages']['Present']['delta'], 5)
            for change in (dict(outputs=None), dict(nr_stages={}), dict(dx12={}), dict(dx12=dict(sr={}))):
                with patch.dict(sample['after_busy'], change), self.assertRaises(ValueError):
                    extract(raw, native_settings=settings)
            for commands in (raw['commands'][:2] + raw['commands'][4:],
                             raw['commands'][:4] + raw['commands'][:2] + raw['commands'][4:]):
                with patch.dict(raw, commands=commands), self.assertRaises(ValueError):
                    extract(raw, native_settings=settings)
        sample['after'].update(sample['after_busy'])
        with patch.object(compare, 'witcher_capture', return_value=(raw, {})), patch.object(Path, 'exists', return_value=False):
            report = compare.consumption([Path('private')])
        self.assertFalse(report['trials'])
        rejected, = report['rejected']
        self.assertEqual(rejected['reason'], 'busy_snapshot')
        self.assertEqual(rejected['observations'], [dict(sample='01-static', busy_edges=['after'])])

    def test_empty_feed_and_stop_counts_do_not_certify_present(self):
        raw = self.capture(probe='stopped')
        sample, = raw['samples']
        for side in ('before', 'after'):
            sample[side]['outputs'] = []
            sample[side]['dx12']['sr']['windows'][0].update(current=True, game_sr=True)
        sample['after_dlss']['sr']['successes'] -= 1
        row, = extract(raw, native_settings={})['windows']
        call = row['native_call']
        self.assertEqual(row['native_view'], dict(end='stopped', events=5, consumer_calls=2))
        self.assertEqual(row['outputs'], [dict(status='no_output_record')])
        self.assertEqual(row['present_work'], dict(status='insufficient', reason='missing_counters'))
        self.assertEqual((call['process_success_delta'], call['instance_success_delta']), (5, 4))
        self.assertEqual(call['scope'], 'last_call')
        self.assertFalse(call['controllable'] or call['backbuffer_confirmed'])
        sample['after']['dx12']['sr']['windows'][0]['generation'] += 1
        with self.assertRaises(ValueError):
            self.native(raw)

    def test_present_work_requires_physical_callbacks_but_no_fixed_base_ratio(self):
        for rr in (False, True):
            raw = self.capture(rr=rr)
            sample, = raw['samples']
            first, last = (sample[k]['dx12']['sr']['windows'][0] for k in ('before', 'after'))
            first['present_work'] = dict(sdk_physical=7, sdk_base=2, selected=6, guides=5, written=4, accepted=3)
            counters = last['present_work'] = first['present_work'].copy()

            def work():
                return extract(raw, native_settings={})['windows'][0]['present_work']

            self.assertEqual(work()['reason'], 'no_physical_callbacks')
            counters['sdk_physical'] += 9
            self.assertEqual(work()['status'], 'no_work_observed')
            counters['sdk_base'] += 3
            self.assertEqual(work()['delta']['sdk_base'], 3)
            for key in ('selected', 'guides', 'written', 'accepted'):
                with patch.dict(counters, {key: counters[key] + 1}):
                    self.assertEqual(work()['status'], 'work_observed')
                    self.assertEqual(work()['delta'][key], 1)
            for changes in [dict(sdk_base=14), dict(accepted=2), dict(guides=True), dict(selected=2**64)]:
                with patch.dict(counters, changes), self.assertRaises(ValueError):
                    work()
            del counters['accepted']
            with self.assertRaises(ValueError):
                work()

    def test_stale_or_mixed_receipts_rejected(self):
        raw = self.capture()
        sample = raw['samples'][0]
        trace = sample['after']['dx12']['sr']
        for target, change in [(trace['ngx'], dict(last_token=9)), (trace['ngx'], dict(successes=20)),
                               (trace['route'], dict(routed=77)), (trace['sl'], dict(sr_ok=70)),
                               (trace, dict(sampled_ns=1)), (trace['ngx'], dict(last_success_ns=10**6)),
                               (trace['windows'][0], dict(render=[1280, 721])), (trace['windows'][0], dict(exact=True)),
                               (raw['commands'][-1], dict(ok=False)), (raw['commands'][-1], dict(id='different')),
                               (sample['after_dlss']['sr'], dict(create_preset=12)),
                               (sample['after']['outputs'][0], dict(epoch=7))]:
            with self.subTest(change=change), patch.dict(target, change), self.assertRaises(ValueError):
                self.native(raw)
        raw = self.capture(rr=True)
        raw['samples'][0]['after']['dx12']['sr']['rr']['generation'] += 1
        with self.assertRaises(ValueError):
            self.native(raw)

    def test_bound_probe_and_stop(self):
        for reason in ('consumer_limit', 'event_limit', 'stopped'):
            raw = self.capture(probe=reason)
            window = extract(raw, native_settings={})['windows'][0]
            self.assertEqual(window['native_view']['end'], reason)
            view = raw['samples'][0]['native_view']
            for target, change in [(view['arm'], dict(generation=2)), (view['status'], dict(consumer_calls=13)),
                                   (view['before'], dict(active=True)), (view['status'], dict(id='wrong')),
                                   (raw['initial_state']['settings'], dict(NeuralUplift=True)),
                                   (raw['samples'][0]['after']['outputs'][0]['demand'], dict(nr=True)),
                                   (raw['plan']['options'], dict(native_view=False)),
                                   (raw['commands'][10]['request'], dict(action='status'))]:
                with self.subTest(change=change), patch.dict(target, change), self.assertRaises(ValueError):
                    self.native(raw)
            raw['commands'].extend(raw['commands'][:2])
            with self.assertRaises(ValueError):
                self.native(raw)

    def test_unexpected_or_missing_probe_is_rejected(self):
        for outcome in ('stopped', 'consumer_limit'):
            raw = self.capture(probe=outcome)
            view = raw['samples'][0]['native_view']
            if outcome == 'stopped':
                view.pop('stop')
            else:
                view['stop'] = view['status']
            with self.assertRaises(ValueError):
                self.native(raw)

    def test_conflicting_present_window_is_diagnostic_only(self):
        raw = self.capture(probe='consumer_limit')
        for side in ('before', 'after'):
            window, = raw['samples'][0][side]['dx12']['sr']['windows']
            window.update(path='Present DLAA', last_call=False, render=window['output'])
        with patch.object(compare, 'witcher_capture', return_value=(raw, {})), patch.object(Path, 'exists', return_value=False):
            result = compare.consumption([Path('private')])
        self.assertFalse(result['trials'])
        rejected, = result['rejected']
        self.assertEqual(rejected['reason'], 'native_window_conflict')
        call = rejected['observations'][0]['native_call']
        self.assertEqual((call['scope'], call['render'], call['window_render']), ('sdk_only', [1280, 720], [2560, 1440]))
        self.assertFalse(call['controllable'] or call['backbuffer_confirmed'])
        self.assertNotIn('private', json.dumps(result))

    def test_incomplete_wrapper_is_rejected_without_path_disclosure(self):
        with patch.object(Path, 'is_file', return_value=True), patch.object(Path, 'exists', return_value=False), \
                patch.object(Path, 'glob', return_value=[]):
            report = compare.consumption([Path('private')])
        self.assertEqual(report['rejected'], [dict(index=1, reason='incomplete_or_unverified_capture')])
        self.assertFalse(report['trials'])


if __name__ == '__main__':
    unittest.main()
