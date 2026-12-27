"""Synthetic Scene Feed comparison checks. No device, driver or game access."""
from copy import deepcopy
from pathlib import Path
import unittest
from unittest.mock import patch

import scene_feed_comparison as compare


def sample_pair():
    size = dict(render_width=1920, render_height=1080, output_width=3840, output_height=2160)
    feature = dict(token=9, active=True, pending=False, requested=dict(enabled=True, preset=11),
                   api='DX11', source='Scene Feed', render_confirmed=True, create_preset=11,
                   create_quality=0, game_mode=-1, ngx_preset=13, successes=25, **size)
    edge = dict(available=True, sr=feature, source='ngx_and_driver', reported_preset=13,
                settings=dict(NRSceneTAA=True, NRDLSSSRPreset=11),
                driver=dict(available=True, failed=False, ambiguous=False, preset=13, evaluated=False, preset_overridden=True))
    last = deepcopy(edge)
    last['sr']['successes'] += 10
    sample = dict(before_dlss=edge, after_dlss=last, before=dict(requested={}, dx11=dict(commits=5, **size)),
                  after=dict(requested={}, dx11=dict(commits=15, **size)))
    period = dict(dlss=dict(before=edge, after=last, stable_scene_feature=True, scene_ngx_preset=13, conflict=False))
    return sample, period, dict(settings=dict(NRSceneTAA=True), requested={}, client=[3840, 2160])


def unified_pair(enabled):
    sample, period, base = sample_pair()
    controls = dict(NRSceneFeed=True, NRUnifiedDLSSSR=enabled, NRDLSSSRMode=0)
    base.update(settings=controls.copy(), requested=controls.copy(), comparison='auto')
    for side in ('before', 'after'):
        sample[side].update(requested=controls.copy(), comparison='auto')
        edge = sample[side + '_dlss']
        edge['settings'] = controls | dict(NRDLSSSRPreset=11)
        if not enabled:
            sample[side]['dx11']['commits'] = 0
            edge['sr'].update(active=False, successes=0)
            edge['sr']['requested']['enabled'] = False
    if not enabled:
        period['dlss'].update(scene_ngx_preset=None, stable_scene_feature=False)
    return sample, period, base


def aggregate_row(name, method='M', fps=150, **conditions):
    return dict(trial=name, method=method, identity=dict(interval='01-static', **conditions),
                details=dict(interval='01-static'), metrics=dict(endpoint_fps=fps), render=[3840, 2160],
                create_quality=5, game_mode=-1, sr_request=11, create_preset=11,
                preset_origin='inherited' if method == 'M' else 'application')


class ComparisonTests(unittest.TestCase):
    def test_unified_reference_keeps_feed_and_mode_fixed_and_switches_only_sr(self):
        active = unified_pair(True)
        reference = unified_pair(False)
        self.assertEqual(compare.verify_method(*active, dict(layers={}), 50), ('M', [1920, 1080]))
        self.assertEqual(compare.verify_method(*reference, {}, 50), ('TAA', None))
        for base in (active[2], reference[2]):
            self.assertEqual(compare.settings_without_method(base['settings'], base),
                             dict(NRSceneFeed=True, NRDLSSSRMode=0))
        legacy = dict(settings=dict(NRSceneTAA=True, NRUnifiedDLSSSR=False))
        self.assertEqual(compare.settings_without_method(legacy['settings'], legacy), dict(NRUnifiedDLSSSR=False))

    def test_unified_comparison_rejects_wrong_feed_or_different_source_mode_and_boundary(self):
        for change in (dict(NRSceneFeed=False), dict(NRUnifiedDLSSSR=False), dict(NRDLSSSRMode=8),
                       dict(NRSceneFeed=1), dict(NRDLSSSRMode=False)):
            sample, period, base = unified_pair(True)
            base['settings'].update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                compare.verify_method(sample, period, base, dict(layers={}), 50)
        sample, period, base = unified_pair(False)
        sample['after']['comparison'] = 'estimated'
        with self.assertRaisesRegex(ValueError, 'boundary'):
            compare.verify_method(sample, period, base, {}, 50)
        sample, period, base = unified_pair(True)
        sample['after_dlss']['settings']['NRDLSSSRMode'] = False
        with self.assertRaisesRegex(ValueError, 'settings changed'):
            compare.verify_method(sample, period, base, dict(layers={}), 50)

    def test_unrestored_inputs_or_different_input_seal_are_rejected(self):
        inputs = dict(original={'settings': 'hash'}, staged={}, driver={})
        inputs['seal'] = compare.digest(inputs)
        lifecycle = dict(status='Passed', cleanupErrors=[], captureCleanupChecks=dict(
            collectorsStopped=True, gameExited=True, originalsRestored=True))
        records = {
            'verified.json': dict(seal=inputs['seal'], restored=True, retained_unchanged=True, runner_result=0),
            'restoration.json': dict(restored=True, errors={}, original_hashes_verified={'settings': True}),
            'guard-complete.json': dict(verified=True, owned_process_exited=True, collectors_stopped=True),
            'artifact-lifecycle.json': lifecycle, 'driver-after.json': {}, 'staged.json': dict(hashes={})}
        with patch.object(compare, 'read', side_effect=lambda p: records[p.name]):
            root = Path('fixture')
            compare.verify_restore(root, root / 'game', inputs)
            records['restoration.json']['original_hashes_verified']['settings'] = False
            with self.assertRaisesRegex(ValueError, 'original files'):
                compare.verify_restore(root, root / 'game', inputs)
            inputs['original']['settings'] = 'different'
            with self.assertRaisesRegex(ValueError, 'input seal'):
                compare.verify_restore(root, root / 'game', inputs)

    def test_reference_never_infers_internal_size_from_the_ini(self):
        sample, period, base = sample_pair()
        base['settings']['NRSceneTAA'] = False
        for side in ('before', 'after'):
            sample[side]['dx11']['commits'] = 0
            sample[side + '_dlss']['settings']['NRSceneTAA'] = False
            sample[side + '_dlss']['sr'].update(active=False, successes=0)
        period['dlss']['scene_ngx_preset'] = None
        self.assertEqual(compare.verify_method(sample, period, base, {}, 50), ('TAA', None))
        sample['after']['dx11']['commits'] = 1
        with self.assertRaisesRegex(ValueError, 'unexpected SR'):
            compare.verify_method(sample, period, base, {}, 50)

    def test_real_report_beats_hint_and_conflicts_reject(self):
        policy = dict(preset=13, layers={'app': {}})
        self.assertEqual(compare.verify_method(*sample_pair(), policy, 50), ('M', [1920, 1080]))
        for change in (dict(token=10), dict(pending=True), dict(source='FSR'), dict(ngx_preset=11),
                       dict(render_confirmed=False), dict(output_height=1080), dict(successes=25)):
            sample, period, base = sample_pair()
            sample['after_dlss']['sr'].update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                compare.verify_method(sample, period, base, policy, 50)
        sample, period, base = sample_pair()
        sample['after_dlss']['driver']['preset'] = 11
        with self.assertRaisesRegex(ValueError, 'conflicting driver'):
            compare.verify_method(sample, period, base, policy, 50)
        with self.assertRaisesRegex(ValueError, 'INI and feature'):
            compare.verify_method(*sample_pair(), policy, 100)
        with self.assertRaisesRegex(ValueError, 'profile preset'):
            compare.verify_method(*sample_pair(), policy | dict(preset=11), 50)

    def test_policy_requires_unchanged_other_layers_and_recovery(self):
        def setting(value, location=0):
            return dict(location=location, value=value, predefined=False)

        app = dict(sr_override=setting(1, 1), sr_preset=setting(13, 1), vsync=setting(0x47814940, 1), limit=setting(0))
        layers = {'global': deepcopy(app), 'base': deepcopy(app), 'app': app}
        request = dict(exe='hash', profile='game', before=layers, want=dict(sr_override=1, sr_preset=11),
                       changes=dict(sr_preset=11))
        applied = deepcopy(layers)
        applied['app']['sr_preset'] = setting(11)
        after = dict(layers=layers, equal=True, conflicts=[])
        settings = dict(VSYNCMODE=dict(value=0x47814940, status=dict(code=0)), FRL_FPS=dict(value=0, status=dict(code=0)))
        inputs = dict(driver=dict(profile=dict(profile='game', settings=settings)), exe='hash', driver_ab=request)
        records = {'before.json': request, 'applied.json': applied, 'restored.json': after}
        with patch.object(compare, 'read', side_effect=lambda p: records[p.name]):
            k = compare.driver_policy(Path('fixture'), inputs)
            self.assertEqual((k['origin'], k['preset']), ('application', 11))
            request.update(changes={}, want=dict(sr_override=1, sr_preset=13))
            applied['app']['sr_preset'] = setting(13, 1)
            m = compare.driver_policy(Path('fixture'), inputs)
            self.assertEqual((m['origin'], m['preset']), ('inherited', 13))
            self.assertEqual(m['layers'], k['layers'])
            applied['global']['limit'] = setting(60)
            with self.assertRaisesRegex(ValueError, 'global or base'):
                compare.driver_policy(Path('fixture'), inputs)
            after['equal'] = False
            with self.assertRaisesRegex(ValueError, 'restoration'):
                compare.driver_policy(Path('fixture'), inputs)

    def test_distinct_clock_domains_and_unbound_samples(self):
        sample = dict(complete=True, start=10, end=40, inputs=[],
                      before_evidence=dict(read_qpc=1, screenshot_begin=4, screenshot_end=5),
                      before_dlss=dict(begin_qpc=2, end_qpc=3),
                      after_evidence=dict(read_qpc=41, screenshot_begin=44, screenshot_end=45),
                      after_dlss=dict(begin_qpc=42, end_qpc=43))
        stamps = [[10, 15, 'H', 'U', 1, 12], [16, 17, 'O', 'U', 2, 17], [19, 25, 'H', 'U', 3, 22]]
        period = dict(start=10, end=40, seconds=.03, clock_check=dict(basis='os', issues={}),
                      content_cadence=dict(fps=200, frames=3, one_percent_low=200, p95_ms=5),
                      domains=dict(hardware=dict(receipts=2, order_issues={}, nonrepeat=dict(reason=None),
                                                 event_cadence=dict(fps=100))), display_status='observed', display_stamps=stamps)
        trace = dict(qpc_frequency=1000, end_qpc=50)
        result = compare.timing(sample, period, trace, 'static', 0)
        self.assertEqual((result['endpoint_fps'], result['hardware_event_hz']), (200, 100))
        self.assertEqual(result['endpoint_mad_ms'], 0)
        self.assertIsNone(result['board_w'])
        with self.assertRaisesRegex(ValueError, 'motion plan'):
            compare.timing(sample, period, trace, 'turn', 0)
        sample['before_dlss']['end_qpc'] = 15
        with self.assertRaisesRegex(ValueError, 'boundary'):
            compare.timing(sample, period, trace, 'static', 0)

    def test_conditions_split_groups_and_single_trial_has_no_repeat_dispersion(self):
        for key in ('session', 'gpu', 'driver', 'scripts', 'clock', 'duration', 'game_ini', 'settings', 'drs', 'save'):
            with self.subTest(key=key):
                rows = [aggregate_row('a', 'K', **{key: 1}), aggregate_row('b', **{key: 2})]
                groups = compare.summarize(rows)
                self.assertEqual(len(groups), 2)
                self.assertTrue(all('m_minus_k' not in group for group in groups))
        rows = [aggregate_row('a', 'K', 200), aggregate_row('b', fps=160), aggregate_row('c', fps=140)]
        group, = compare.summarize(rows)
        self.assertEqual(group['m_minus_k']['endpoint_fps'], -50)
        self.assertIsNone(group['methods']['K']['metrics']['endpoint_fps']['mad'])
        self.assertEqual(group['methods']['M']['metrics']['endpoint_fps']['mad'], 10)
        rows[-1]['create_preset'] = 13
        self.assertNotIn('m_minus_k', compare.summarize(rows)[0])

    def test_duplicate_trace_and_missing_receipts_do_not_enter_aggregates(self):
        trials = [('same', [aggregate_row('a')]), ('same', [aggregate_row('b')]), KeyError('private')]
        with patch.object(compare, 'trial', side_effect=trials):
            report = compare.compare([Path('a'), Path('b'), Path('c')], {})
        self.assertEqual(len(report['rows']), 1)
        self.assertEqual(len(report['rejected']), 2)
        self.assertNotIn('private', str(report))

    def test_mixed_legacy_and_unified_trials_retain_distinct_source_evidence(self):
        for current in ('K', 'M'):
            trials = [(kind, [aggregate_row(kind, kind, **({'comparison': 'auto'} if kind == current else {}))])
                      for kind in ('K', 'M')]
            with patch.object(compare, 'trial', side_effect=trials):
                report = compare.compare([Path('K'), Path('M')], {})
            self.assertEqual(len(report['groups']), 2)
            self.assertEqual(report['separated'][0]['different'], ['comparison'])


if __name__ == '__main__':
    unittest.main()
