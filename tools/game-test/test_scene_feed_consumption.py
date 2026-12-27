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


if __name__ == '__main__':
    unittest.main()
