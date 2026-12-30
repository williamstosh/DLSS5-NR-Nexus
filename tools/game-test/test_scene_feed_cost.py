import unittest
from pathlib import Path
from unittest.mock import patch

import bridge_metrics as bm
import scene_feed_cost as cost


def shown(t, role='B', hardware=True, present=None, chain=5):
    receipt = bm.Receipt(t, t, hardware, role, (1, 0), 0, 0, 0, present if present is not None else t)
    return bm.Packet(chain, t - 1, 'S', 42, [receipt])


def scene(task, t, **fields):
    return dict(pid=1, task=task, qpc=t, fields=fields)


def reading(event, t, begin, hint='config', expected=1):
    return scene('SceneMotionReading', t, Event=event, Hint=hint, StartQpc=str(begin), ObservedQpc=str(t),
                 Layout='100', Format='34', Expected=str(expected), Best='1', Pairs='4', Skipped='3',
                 Turned='false', FlipKnown='true', ByMovers='false')


def capture(*events):
    return dict(identity=dict(pid=1, qpc_frequency=1000, session='test'), start=1, end=201,
                hwnd=42, packets=[shown(10), shown(25, 'G'), shown(70), shown(80, 'G')],
                source_basis='application_entry_qpc', events=list(events), frames=[])


def used(t, sequence, **extra):
    fields = dict(Consumer='sr', Output='1', OutputDevice='2', OutputView='0', OutputGeneration='4',
                  Epoch='5', Sequence=str(sequence), Motion='discovered', Depth='discovered',
                  RenderWidth='1280', RenderHeight='720', OutputWidth='1920', OutputHeight='1080')
    return scene('SceneConsumer', t, **(fields | extra))


def dev(t, calls, generation=1):
    timer = dict(calls=calls, samples=calls // 2, qpc=calls * 4, max_qpc=10)
    cpu = dict(qpc_frequency=1000, windows=calls, unmap=timer)
    dx = dict(cpu_us=dict(evaluate=calls * 5), constants=dict(cpu=cpu), audit=dict(motion_checks=calls))
    return dict(qpc=t, finish=t + 1, scene=dict(discovery_generation=generation, dx11=dx,
                                               database=dict(ready=True, fields=[dict(method='motion.decode')])))


class Cost(unittest.TestCase):
    def test_nearest_rank_stalls_and_event_edges(self):
        self.assertEqual(cost.distribution(range(1, 1001)), dict(
            n=1000, max_ms=1000, p50_ms=500, p95_ms=950, p99_ms=990, p999_ms=999))
        stats = cost.cadence([[1, 11, 31], [500, 510]], 1000, 10,
                             [(11, 'before'), (12, 'inside'), (31, 'inside')], [])
        self.assertEqual((stats['n'], stats['stutters'], stats['stutter_ms'], stats['excess_ms']), (3, 1, 20, 10))
        self.assertEqual(stats['intervals'][0]['events'], {'inside': 2})
        self.assertEqual(stats['stutters_by_event'], {'inside': 1})
        self.assertIsNone(cost.cadence([[1], [2]], 1000, 1, [], []))
        self.assertEqual(cost.cadence([[1, 1]], 1000, 1, [], [])['reason'], 'nonmonotonic_clock')

    def test_explicit_stages_and_unknown_source(self):
        data = capture()
        extra = dict(data['identity'], windows=[dict(name='compile', kind='shader_compile', start=20, end=75)])
        result = cost.analyze(data, 30, extra=extra)
        self.assertNotIn('shader_compile', result['missing_windows'])
        self.assertIn('load', result['missing_windows'])
        period = result['periods']['capture']
        self.assertIsNone(period['metrics']['base_fps'])
        self.assertEqual(period['display']['hardware_base']['n'], 1)
        self.assertEqual(period['display']['hardware_content']['stutters_by_event'], {'window/compile': 1})
        self.assertEqual(result['periods']['compile']['metrics']['stutter_ms'], 45)
        for params in (dict(extra, pid=99), dict(extra, qpc_frequency=7), dict(extra, session='wrong')):
            with self.assertRaises(ValueError):
                cost.analyze(data, extra=params)

    def test_no_hardware_interval_across_os_unknown_or_repeated(self):
        data = capture()
        data['packets'] = [shown(10), shown(20, 'R'), shown(30), shown(40, hardware=False), shown(100),
                           shown(110, 'U'), bm.Packet(5, 120, 'U', 42, []), shown(180)]
        result = cost.analyze(data)['periods']['capture']
        display = result['display']
        self.assertEqual(display['hardware_content']['n'], 2)
        self.assertEqual(display['hardware_content']['stutters'], 0)
        self.assertEqual(display['os_content']['stutters'], 1)
        self.assertIsNone(display['hardware_base'])
        self.assertIsNone(result['metrics']['display_fps'])
        self.assertIsNone(result['metrics']['stutters'])

    def test_conflicting_clock_chain_and_present_id(self):
        for final, reason in ((shown(14), 'nonmonotonic_present'),
                              (shown(95)._replace(start=110), 'invalid_hardware_clock'),
                              (shown(99, present=15), 'invalid_hardware_present_id'),
                              (shown(99, chain=9), 'ambiguous_chain_or_hwnd')):
            data = capture()
            data['packets'].append(final)
            result = cost.analyze(data)['periods']['capture']
            self.assertEqual(result['display']['reason'], reason)
            self.assertIsNone(result['metrics']['p99_ms'])

    def test_only_completed_independent_predictions_score(self):
        data = capture(reading('start', 10, 9), reading('proven', 40, 9, expected=9),
                       reading('direct', 50, 48, 'database'), reading('lost', 70, 48, 'database'),
                       reading('proven', 90, 79, 'local'), reading('start', 99, 98))
        result = cost.analyze(data)
        rates = result['learning']['predictions']
        self.assertEqual(rates['config']['mismatch_rate'], 1)
        self.assertEqual(rates['database']['direct_losses'], 1)
        self.assertIsNone(rates['database']['mismatch_rate'])
        self.assertIsNone(rates['local']['mismatch_rate'])
        self.assertEqual(set(result['periods']), {'capture', 'learning-1', 'first_direct'})
        self.assertIn('first_observed', result['missing_windows'])

    def test_camera_window_edges_and_consumer_identity(self):
        def observed(t):
            return scene('SceneCameraOwners11', t, Observer='a', WindowFrames='61', GpuCopies='122',
                         GpuBytes='610', MappedResources='1', Skipped='3', Recoveries='2', Alone='true')
        use = scene('SceneConsumer', 20, Consumer='nr', Output='1', OutputDevice='2', OutputView='3',
                    OutputGeneration='4', Epoch='5', Sequence='6', Motion='reconstructed', Depth='plane')
        data = capture(observed(1), observed(90), observed(201), use, use)
        result = cost.analyze(data)
        period = result['periods']['capture']
        self.assertEqual(period['cameras'][0]['windows'], 1)
        self.assertEqual(period['cameras'][0]['copies_per_frame'], 2)
        self.assertEqual(period['consumers'], {'nr/reconstructed/plane': 1})
        self.assertEqual(result['periods']['first_observed']['window']['anchor'], 20)

    def test_source_and_gpu_are_separate_from_present(self):
        data = capture()
        data['frames'] = [dict(begin=t, end=t+5, stream=1, sequence=i, gpu_copy_us=250)
                          for t, i in ((10, 1), (30, 2), (130, 4), (150, 5))]
        result = cost.analyze(data)['periods']['capture']
        self.assertEqual(result['source']['cadence']['n'], 2)
        self.assertEqual(result['metrics']['base_fps'], 50)
        self.assertEqual(result['source']['cpu_elapsed']['p99_ms'], 5)
        self.assertEqual(result['source']['gpu_copy']['p50_ms'], .25)
        self.assertNotEqual(result['metrics']['base_fps'], result['metrics']['display_fps'])

    def test_pair_learning_by_layout_instead_of_capture_order(self):
        a, b = reading('start', 20, 19), reading('proven', 70, 19)
        left = cost.analyze(capture(a, b))
        right = cost.analyze(capture(reading('direct', 10, 8), a, b))
        pair = cost.compare((left, None), (right, None), [])
        self.assertEqual(pair['corresponding_windows']['learning-1'], 'learning-2')
        self.assertFalse(pair['conditions']['matched_recorded_conditions'])

    def test_first_motion_delivery_uses_producer_clock_not_next_frame(self):
        data = capture(reading('start', 11, 10), reading('proven', 21, 10),
                       used(22, 1), used(23, 2, DecodeStartQpc='10', Motion='nvof'),
                       used(24, 3, DecodeStartQpc='10', Consumer='guides'),
                       used(25, 4, DecodeStartQpc='10') | dict(pid=2),
                       used(31, 5, DecodeStartQpc='10'), used(35, 6, DecodeStartQpc='10'),
                       used(36, 6, DecodeStartQpc='10', Consumer='fg', Depth='plane'),
                       reading('lost', 40, 10), used(44, 7, DecodeStartQpc='10', Consumer='nr'))
        result = cost.analyze(data)
        decision, lost = result['learning']['outcomes']
        self.assertEqual(decision['first_use'], {
            'sr': dict(sequence=5, qpc=31, depth='discovered', from_start_ms=21, from_decision_ms=10),
            'fg': dict(sequence=6, qpc=36, depth='plane', from_start_ms=26, from_decision_ms=15)})
        self.assertNotIn('first_use', lost)
        self.assertIn('first_targeted', result['missing_windows'])
        # Two observations can share a QPC tick. Neither may claim the receipt.
        other = reading('direct', 12, 10)
        other['fields']['Layout'] = '101'
        data['events'].append(other)
        self.assertFalse(any('first_use' in d for d in cost.analyze(data)['learning']['outcomes']))

    def test_reject_unrelated_or_damaged_presentmon(self):
        for field in (dict(pid=2), dict(hz=60), dict(reason='collector_lost')):
            with patch.object(bm, 'read_wire', return_value=dict(dict(pid=1, hz=1000, reason=None), **field)):
                with self.assertRaises(ValueError):
                    cost.packets(None, 1, 1000)

    def test_archived_periods_have_no_full_trace_or_cpu_timing(self):
        p = dict(name='01-static', start=1, end=100, display_status='observed', chain=5,
                 display_stamps=[[10, 12, 'H', 'G', 1, 11, 0, 0, 0], [20, 23, 'H', 'B', 2, 21, 0, 0, 0]])
        report = dict(schema='scene-feed-performance/1', trace=dict(
            valid=True, pid=1, qpc_frequency=1000, session='test', sha256='saved', hwnd=42), periods=[p])
        result = cost.analyze(cost.archived(report), perf=report)
        self.assertIn('capture', result['missing_windows'])
        self.assertIsNone(result['learning'])
        display = result['periods']['01-static']['display']
        self.assertNotIn('output_present', display)
        self.assertEqual(display['hardware_content']['p999_ms'], 11)

    def test_decomposed_cpu_uses_deltas_and_never_relabels_lifetime_peaks(self):
        rows = [dev(10, 8), dev(80, 12)]
        result = cost.snapshot_cost(rows, 1000)
        timing = result['constants']['stages']['unmap']
        self.assertEqual(timing['calls'], 4)
        self.assertEqual(timing['samples'], 2)
        self.assertEqual(timing['sampled_us'], 16000)
        self.assertEqual(timing['mean_sample_us'], 8000)
        self.assertIsNone(timing['new_peak_us'])
        self.assertEqual(result['cpu_us']['evaluate'], 20)
        self.assertIsNone(result['cpu_us']['decode'])
        self.assertEqual(result['audit_delta']['motion_checks'], 4)
        self.assertIsNone(cost.snapshot_cost([rows[0]], 1000)['constants'])
        reset = cost.snapshot_cost([rows[0], dev(40, 1), rows[1]], 1000)
        self.assertIsNone(reset['constants']['stages']['unmap'])
        self.assertIsNone(reset['cpu_us'])
        self.assertIsNone(cost.snapshot_cost([rows[0], dev(80, 20, 2)], 1000)['audit_delta'])
        with self.assertRaises(ValueError):
            cost.snapshot_cost(rows, 2000)
        del rows[0]['scene']['dx11']['constants']['cpu']['unmap']
        self.assertIsNone(cost.snapshot_cost(rows, 1000)['constants']['stages']['unmap'])

    def test_only_interior_timers_or_explicit_brackets(self):
        rows = [dev(5, 1), dev(25, 2), dev(50, 8), dev(79, 13)]
        w = dict(name='sample', start=20, end=80)
        result = cost.window_cost(dict(snapshots=rows), w, 1000)
        self.assertEqual(result['reads'], 2)
        self.assertEqual(result['constants']['windows'], 6)
        sample = dict(w, before=rows[0]['scene'], after=rows[-1]['scene'],
                      before_evidence=dict(read_qpc=5), after_evidence=dict(read_qpc=90))
        result = cost.window_cost(dict(samples=[sample]), w, 1000)
        self.assertEqual(result['scope'], 'bracketing_reads')
        self.assertEqual(result['constants']['windows'], 12)

    def test_real_receiver_rules_and_separate_decode(self):
        fields = dict(MotionMethod='dx11.temporal', MotionLayout='100', MotionField='motion', MotionFormat='0',
                      MotionSource='shared', MotionDirect='true', DecodeMethod='motion.decode', DecodeLayout='0x40',
                      DecodeField='motion', DecodeFormat='34', DecodeSource='local', DecodeDirect='1',
                      DepthMethod='dx11.temporal', DepthLayout='100', DepthField='depth', DepthFormat='21',
                      DepthSource='combined', DepthDirect='false')
        a = used(40, 2, **fields)
        data = capture(reading('direct', 15, 14, 'database'), used(20, 1), a, a, used(60, 3, **fields),
                       used(120, 5, **fields), used(140, 6, **fields, OutputView='2'))
        data['snapshots'] = [dev(10, 3), dev(150, 4)]
        result = cost.analyze(data)
        periods = result['periods']
        self.assertEqual(periods['first_direct']['window']['anchor'], 15)
        self.assertEqual(periods['first_targeted']['window']['anchor'], 40)
        old, current = periods['capture']['consumer_streams']
        self.assertIsNone(old['rules'])
        self.assertEqual(current['frames'], 4)
        self.assertEqual(current['receipt_cadence']['n'], 1)
        self.assertEqual([(r['binding'], r['direct']) for r in current['rules']],
                         [('motion', True), ('decode', True), ('depth', False)])
        self.assertEqual(current['rules'][1]['layout'], '0000000000000040')
        self.assertEqual(current['rules'][0]['format'], 0)
        self.assertIsNone(periods['first_targeted']['metrics']['base_p99_ms'])
        self.assertEqual(periods['capture']['dev']['database_observed']['first']['ready'], True)

    def test_object_binding_is_a_contributor_only_for_the_composed_field(self):
        fields = dict(Motion='reconstructed', MotionMethod='shader.srv', MotionLayout='100',
                      MotionField='motion', MotionSource='shared', MotionDirect='true', MotionFormat='11')
        self.assertFalse(list(cost.delivered_rules(fields)))
        fields['ObjectInput'] = '1'
        self.assertEqual(list(cost.delivered_rules(fields)),
                         [('object_input', 'motion', 'shader.srv', '0000000000000064', 11, 'shared', True)])
        for source in ('nvof', 'game', 'none'):
            self.assertFalse(list(cost.delivered_rules(fields | {'Motion': source})))
        self.assertEqual(next(cost.delivered_rules(fields | {'Motion': 'discovered'}))[0], 'motion')

    def test_ordinary_present_uses_the_correlated_callback_and_owner(self):
        fields = dict(Frontend='307', Window='42', Generation='1', SourceEpoch='5', SourceSequence='9',
                      EntryQpc='23', ReturnQpc='30', OwnerEnterQpc='25', OwnerReturnQpc='28', Result='0')
        trace = dict(application=[scene('Dx11OrdinaryApplicationPresent', 31, **(fields | changes))
                                  for changes in ({}, {'Window': '99'}, {'Result': '1'}, {'SourceSequence': '0'})])
        frames = list(cost.application(trace, 42))
        self.assertEqual(len(frames), 1)
        self.assertEqual((frames[0]['begin'], frames[0]['enter'], frames[0]['leave'], frames[0]['end']),
                         (23, 25, 28, 30))
        data = capture()
        data['frames'] = frames
        result = cost.analyze(data)['periods']['capture']['source']
        self.assertEqual(result['cpu_elapsed']['p50_ms'], 7)
        self.assertEqual(result['owner_elapsed']['p50_ms'], 3)
        self.assertIsNone(result['gpu_copy'])

    def test_screenshot_overlap_marks_the_gap_without_excluding_it(self):
        data = capture()
        data['samples'] = [dict(name='static', start=65, end=110,
                                before_evidence=dict(screenshot_begin=30, screenshot_end=56))]
        periods = cost.analyze(data)['periods']
        display = periods['capture']['display']['hardware_content']
        self.assertEqual((display['n'], display['stutters'], display['stutter_ms']), (3, 1, 45))
        self.assertEqual(display['stutters_by_stage'], {'screenshot': 1, 'static': 1})
        self.assertIn('window/static-before-screenshot', display['intervals'][0]['events'])

    def test_archived_boundaries_require_the_original_lifetime_and_session(self):
        trace = dict(valid=True, pid=7, hwnd=42, session='session', sha256='saved', process_created_filetime=12,
                     qpc_frequency=1000)
        p = dict(name='scene', start=12, end=80, display_status='unavailable')
        report = dict(schema='scene-feed-performance/1', trace=trace, periods=[p], script_sha256='abc', plan={})
        meta = dict(complete=True, trace=trace, identity=dict(pid=7, hwnd=42, created=12), qpc_frequency=1000,
                    script_sha256='abc', plan={}, samples=[dict(p, before=dev(10, 5)['scene'], after=dev(85, 9)['scene'],
                                    before_evidence=dict(read_qpc=10), after_evidence=dict(read_qpc=85))])
        result = cost.analyze(cost.archived(report, meta), perf=report)
        self.assertEqual(result['periods']['scene']['dev']['cpu_us']['evaluate'], 20)
        self.assertIsNone(result['periods']['scene']['consumers'])
        for mutation in (dict(trace=dict(trace, session='other')), dict(samples=[dict(p, end=79)]),
                         dict(identity=dict(meta['identity'], created=22))):
            with self.assertRaises(ValueError):
                cost.archived(report, meta | mutation)

    def test_lookup_guide_fallback_and_conflicts_do_not_prove_delivery(self):
        fields = dict(DecodeMethod='motion.decode', DecodeLayout='100', DecodeField='motion', DecodeFormat='34',
                      DecodeSource='local', DecodeDirect='1')
        data = capture(reading('direct', 5, 4), used(10, 1, **fields, Consumer='guides'),
                       used(20, 2, **fields, Motion='nvof'), used(30, 3, **fields), used(31, 3, Motion='reconstructed'))
        data['snapshots'] = [dev(10, 1), dev(100, 8)]
        result = cost.analyze(data)
        self.assertIn('first_targeted', result['missing_windows'])
        self.assertEqual(result['periods']['capture']['consumers'],
                         {'guides/discovered/discovered': 1, 'sr/nvof/discovered': 1})

    def test_forest_windows_retain_action_times_and_post_turn_scope(self):
        inputs = [dict(time=t, camera_dx=4, scene=label + '.png') for t, label in
                  ((15, 'cabin'), (25, 'outside'), (26, 'outside'))]
        windows = cost.forest_windows(inputs, [dict(time=10, qpc=2000)], 1000)
        self.assertEqual([(w['name'], w['start'], w['end']) for w in windows], [
            ('before_walk', 2000, 6200), ('cabin_walk', 7000, 10000), ('sweep', 17000, 18150),
            ('stable', 20000, 30000)])
        self.assertEqual(cost.forest_windows(inputs[1:], [], 1000), [])

    def test_same_semantics_require_consumer_dimensions_and_layout(self):
        def report(layout='100', game='a', consumer='sr'):
            data = capture(used(30, 3, DecodeMethod='motion.decode', DecodeLayout=layout, DecodeFormat='34',
                                DecodeField='motion', DecodeSource='local', DecodeDirect='1', Consumer=consumer))
            data['context'] = dict(game=game, build='1', scene='forest')
            return cost.analyze(data), None
        same = cost.compare(report(), report(), [])
        self.assertTrue(same['scope_checks']['capture']['matched_scope'])
        self.assertFalse(same['conditions']['matched_recorded_conditions'])
        for other in (report('102'), report(game='b'), report(consumer='nr')):
            pair = cost.compare(report(), other, [])
            self.assertFalse(pair['scope_checks']['capture']['matched_scope'])
            self.assertNotIn('capture', pair['second_minus_first'])

    def test_cold_and_warm_observations_are_not_direct_bindings(self):
        first = capture(reading('start', 10, 9, 'engine'), reading('proven', 80, 9, 'engine'))
        first['seed'] = False
        second = capture(reading('start', 10, 9), reading('proven', 40, 9))
        second['seed'] = True
        pair = cost.reading_arms(cost.analyze(first), cost.analyze(second))
        self.assertEqual([d['phase'] for d in pair[0]['observations']], ['unseeded_learning', 'config_recheck'])
        second['events'][1]['fields']['Turned'] = 'true'
        self.assertFalse(cost.reading_arms(cost.analyze(first), cost.analyze(second)))

    def test_load_and_transition_accounting_is_per_stall(self):
        data = capture()
        data['frames'] = [dict(begin=t, end=t+1, stream=1, sequence=i) for i, t in enumerate([10, 25, 70, 80])]
        extra = dict(data['identity'], windows=[dict(name=name, kind=kind, start=30, end=60)
                     for name, kind in [('initial', 'load'), ('area', 'transition'), ('map', 'transition')]])
        period = cost.analyze(data, 30, extra=extra)['periods']['capture']
        self.assertEqual(period['metrics']['base_stutters'], 1)
        self.assertEqual(period['metrics']['base_p999_ms'], 45)
        self.assertEqual(period['metrics']['base_stutter_ms'], 45)
        self.assertEqual(period['metrics']['hardware_base_p99_ms'], 60)
        self.assertEqual(period['display']['hardware_content']['stutters_by_stage'], {'load': 1, 'transition': 1})
        self.assertEqual(period['source']['cadence']['stutter_ms_by_stage']['transition'], 45)

    def test_luma_only_compares_shared_cpu_work_and_keeps_warp_separate(self):
        line = ' samples=2 per_sample=4 p50_us=1 p95_us=2'
        raw = '\n'.join(['GPU fixture: Test software=1',
                         'layout=Stray_DX11_0x3DE48FAE shader=fixture size=3840x2160 b0=4096 b1=8192 input=synthetic',
                         'cpu.shared.luma_cs_resources' + line, 'cpu.shared.nexus_view_reader_subset' + line,
                         'cpu.separate.nexus_observe_known_pass' + line, 'warp.separate.nexus_guides' + line,
                         'PASS WARP DX11 capture cost, native 4K layout'])
        with cost.project_temporary_directory() as folder:
            p = Path(folder) / 'fixture.log'
            p.write_text(raw)
            warp = cost.luma_reference(p)
            self.assertIsNone(warp['nexus_gpu'])
            self.assertEqual(warp['nexus_warp']['samples'], 2)
            self.assertEqual(warp['shared_cpu']['nexus_minus_luma_us']['p95_us'], 0)
            self.assertNotIn('nexus_observe_known_pass', warp['shared_cpu'])
            physical = raw.replace('WARP', 'NATIVE_GPU').replace('software=1', 'software=0').replace('warp.', 'gpu.')
            p.write_text(physical)
            hardware = cost.luma_reference(p)
            self.assertIsNone(hardware['luma_gpu'])
            self.assertIsNone(hardware['nexus_warp'])
            self.assertEqual(hardware['nexus_gpu']['samples'], 2)
            for invalid in (raw.replace('software=1', 'software=0'), raw.replace('samples=2', 'samples=1', 1),
                            physical.replace('gpu.', 'warp.'), raw.replace('PASS', 'FAIL')):
                p.write_text(invalid)
                with self.assertRaises(ValueError):
                    cost.luma_reference(p)


if __name__ == '__main__':
    unittest.main()
