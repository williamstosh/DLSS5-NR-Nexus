import unittest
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


if __name__ == '__main__':
    unittest.main()
