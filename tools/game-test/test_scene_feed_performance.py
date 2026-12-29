"""Offline Scene Feed timing, attribution and protected capture contracts."""
from contextlib import contextmanager
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from bridge_metrics import Packet, Receipt
import scene_feed_performance as perf

sys.path.insert(0, str(perf.ROOT / 'tools'))
from project_temp import project_temporary_directory


def packet(t, *, chain=3, hwnd=9, hardware=True, stamp=None, os_stamp=0, layer=0):
    d = Receipt(stamp or t + 2, os_stamp or (0 if hardware else t + 2), hardware, 'B',
                (1, layer), 0, 0, 0, t)
    return Packet(chain, t, 'S', hwnd, [d])


class SceneFeedPerformanceTests(unittest.TestCase):
    def test_camera_pad_is_removed_even_if_sampling_stops(self):
        meta = dict(plan=dict(samples=['pan-right']))
        with (project_temporary_directory() as temp,
              patch.object(perf.runner, 'sha', return_value=perf.virtual_controller.VERIFIED_SHA256),
              patch.object(perf.virtual_controller, 'BoundController') as factory):
            pad = factory.return_value
            pad.slot, pad.removed = 1, True
            with self.assertRaises(TimeoutError):
                with perf.camera_controller(Path(temp), self.owner, dict(controller_path='qualified'), meta) as bound:
                    self.assertIs(bound, pad)
                    raise TimeoutError
            pad.attach.assert_called_once()
            pad.close.assert_called_once()
            self.assertTrue(meta['camera_pad']['removed'])

    owner = dict(pid=42, hwnd=9, created=77, path='game.exe')
    sample = dict(name='01-static', start=10, end=100)

    def period(self, packets, runs=(), **changes):
        wire = dict(pid=42, hz=1000, reason=None, packets=packets) | changes
        return perf.period(wire, dict(sdk_runs=runs, attempts=[]), self.owner, self.sample,
                           dict(status='unavailable', samples=[]), [])

    def test_hwnd_and_both_window_edges_gate_physical_stamps(self):
        result = self.period([packet(8), packet(10), packet(12, chain=5, hwnd=8),
                              packet(25), packet(98), packet(100)])
        self.assertEqual([s[0] for s in result['display_stamps']], [10, 25])
        self.assertEqual(result['clock_check']['basis'], 'hardware')
        self.assertEqual(result['content_cadence']['intervals'], 1)
        self.assertIsNone(result['gpu_busy_ms'])
        self.assertEqual((result['power_status'], result['sdk_status']), ('unavailable', 'unavailable'))

    def test_mixed_clocks_use_only_separate_os_stamps_or_no_common_cadence(self):
        result = self.period([packet(10, os_stamp=14), packet(25, hardware=False)])
        self.assertEqual(result['clock_check']['basis'], 'os')
        self.assertAlmostEqual(result['content_cadence']['fps'], 1000 / 13)
        self.assertEqual([result['domains'][d]['receipts'] for d in ('hardware', 'os_only')], [1, 1])
        result = self.period([packet(10), packet(25, hardware=False)])
        self.assertNotIn('content_cadence', result)
        self.assertEqual(result['clock_check']['issues'], {'missing': 1})

    def test_conflicting_chains_planes_and_windows_do_not_count(self):
        for other in (packet(20, chain=7), packet(20, hwnd=33), packet(20, layer=2), packet(15)):
            result = self.period([packet(15), other])
            self.assertEqual(result['display_status'], 'unavailable')
        for mismatch in (dict(reason='collector_lost'), dict(pid=43)):
            with self.assertRaises(ValueError):
                self.period([packet(15)], **mismatch)

    def test_repeated_scan_id_does_not_establish_whole_refresh_rate(self):
        a, b = packet(10), packet(20)
        b.displays[0] = b.displays[0]._replace(present_id=a.displays[0].present_id)
        result = self.period([a, b])
        self.assertNotIn('content_cadence', result)
        self.assertEqual(result['clock_check']['issues'], {'invalid_hardware_present_id': 1})

    def test_sdk_is_filtered_by_its_own_pid_physical_chain_and_times(self):
        run = dict(pid=42, physical_swapchain=3, run_begin_qpc=10, run_end_qpc=24,
                   source_sequence=2, phase=1, model_generation=1, sdk_result=0)
        rows = [run, run | dict(pid=21), run | dict(physical_swapchain=11),
                run | dict(run_begin_qpc=9), run | dict(run_end_qpc=100)]
        self.assertEqual(len(self.period([packet(15)], rows)['sdk_runs']), 1)

    def test_active_device_is_distinct_from_startup_probes(self):
        with project_temporary_directory() as folder:
            target = dict(ordinary_runtime_directory=folder)
            path = Path(folder) / 'ReShade.log'
            text = ("ReShade into 'game.exe'\nactive_luid=00000000:00000003\n"
                    "NR runtime GPU identity for active device LUID 00000000:0000000A: NVIDIA GPU device 0x2B87\n")
            path.write_text(text)
            self.assertEqual(perf.runtime_identity(target, self.owner)['luid_low'], 10)
            path.write_text(text + text.replace('0000000A', '0000000B'))
            self.assertIsNone(perf.runtime_identity(target, self.owner))

    def test_nr_off_requires_one_render_adapter_and_the_owned_presenting_window(self):
        with project_temporary_directory() as folder:
            target = dict(ordinary_runtime_directory=folder)
            path = Path(folder) / 'ReShade.log'
            text = ("ReShade into 'game.exe'\n"
                    'Registered add-on "NR Nexus"\nactive_luid=00000000:000000AA\n'
                    'Unregistered add-on "NR Nexus".\nRegistered add-on "NR Nexus"\n'
                    'active_luid=00000000:00000042\nCreateSwapChainForHwnd(this = 01, hWnd = 0009, pDesc = 02)\n'
                    'NR-VERDICT v3 state=OFF presents=12 build=v2.3.0 api=d3d11 path=present\n')
            with patch.object(perf.bridge_telemetry, 'adapter_address', return_value=(1, 0, 0, 0x2b8710de)) as pci:
                path.write_text(text)
                self.assertEqual(perf.runtime_identity(target, self.owner), dict(luid_high=0, luid_low=66, device=0x2b87))
                pci.assert_called_once_with(66, 0)
                for bad in (text.replace('0009,', '0010,'), text.replace('presents=12', 'presents=0'),
                            text + 'active_luid=00000000:00000099\n'):
                    path.write_text(bad)
                    self.assertIsNone(perf.runtime_identity(target, self.owner))

    def test_witcher_needs_live_process_engine_and_same_window_after_probe_unload(self):
        active = 'pid_42_luid_0x00000000_0x00000041_phys_0_eng_0_engtype_3D'
        other = active.replace('00000041', '00000042')
        rows = [(active, 0, 35.5), (active.replace('pid_42', 'pid_420'), 0, 70), (other, 0, 0),
                (other.replace('3D', 'Copy'), 0, 31)]
        self.assertEqual(perf.unique_engine(42, rows), ('00000000', '00000041'))
        self.assertIsNone(perf.unique_engine(42, rows[1:]))
        self.assertIsNone(perf.unique_engine(42, rows + [(other, 1, 1)]))
        self.assertIsNone(perf.unique_engine(42, rows + [(other, 2, 1)]))
        with project_temporary_directory() as folder:
            target = dict(game='witcher3', ordinary_runtime_directory=folder)
            path = Path(folder) / 'ReShade.log'
            text = ("ReShade into 'game.exe'\n"
                    'Registered add-on "NR Nexus"\nactive_luid=00000000:000000AA\n'
                    'Unregistered add-on "NR Nexus".\nRegistered add-on "NR Nexus"\n'
                    'CreateSwapChainForHwnd(this = 01, hWnd = 0009, pDesc = 02)\n'
                    'NR-VERDICT v3 state=OFF presents=12 build=v2.3.0 api=d3d12 path=present\n')
            path.write_text(text)
            with (patch.dict(perf.os.environ, NR_NEXUS_BRIDGE_TELEMETRY='1'),
                  patch.object(perf, 'active_3d_adapter', return_value=perf.unique_engine(42, rows)) as detector,
                  patch.object(perf.bridge_telemetry, 'adapter_address', return_value=(1, 0, 0, 0x2b8710de)) as pci):
                self.assertEqual(perf.runtime_identity(target, self.owner)['luid_low'], 65)
                pci.assert_called_once_with(65, 0)
                detector.side_effect = OSError('counters unavailable')
                self.assertIsNone(perf.runtime_identity(target, self.owner))
                path.write_text(text.replace('0009,', '0008,'))
                self.assertIsNone(perf.runtime_identity(target, self.owner))
                self.assertEqual(detector.call_count, 2)

    def test_witcher_smoke_requires_verified_save_and_loaded_candidate(self):
        addon = 'probe.addon64'
        target = dict(scenario='smoke', app_id='292030', control_backend='script', save_sha256='1' * 64,
                      addon_absent_control=False, witcher_upscaler_probe=True, required_module=addon,
                      addon_sha256='2' * 64, debugger_cli_sha256='3' * 64)
        loaded = dict(process=self.owner, expected_path=addon, matching_paths=[addon], modules=[addon],
                      expected_sha256=target['addon_sha256'], actual_sha256=target['addon_sha256'])
        inventory = dict(process=self.owner, status='enumerated', paths_truncated=False, modules=[
            dict(path='game.exe', hash_status='hashed', disk_sha256='4' * 64),
            dict(path=addon, hash_status='hashed', disk_sha256=target['addon_sha256'])])
        save = dict(save_sha256=target['save_sha256'], result=['state', 'gameplay_ready'])
        probe = dict(pid=42, enabled={'dlss': True}, graphics_aa_mode='4')
        receipts = {'loaded-modules.json': loaded, 'verified-module-identities.json': inventory,
                    'load-state.json': save, 'game-upscaler.json': probe}
        with patch.object(perf, 'read', side_effect=lambda p: receipts[p.name]):
            _, scene = perf.witcher_baseline(Path('.'), target, self.owner)
            self.assertEqual(scene['build'], '4' * 64)
            self.assertTrue(scene['witcher']['upscaler']['dlss'])
            for obj, changes in [(save, dict(save_sha256='5' * 64)), (inventory, dict(paths_truncated=True)),
                                 (loaded, dict(matching_paths=[])), (loaded, dict(actual_sha256='6' * 64)),
                                 (loaded, dict(process=self.owner | dict(created=99))), (probe, dict(pid=43))]:
                with patch.dict(obj, changes), self.assertRaises(RuntimeError):
                    perf.witcher_baseline(Path('.'), target, self.owner)

    def test_re4_isolated_dll_paths_compare_relative_to_the_fixture_only(self):
        with project_temporary_directory() as tmp:
            folder = Path(tmp)
            for name in ('first', 'second'):
                stage = folder / name / 'fixture'
                other = str(folder / 'external' / 'other.dll')
                target = dict(external_addon_path=str(stage / 'addon'), reference_sha256='reviewed')
                base = dict(modules={str(stage / 'NR-Nexus' / 'runtime.dll'): 'one', other: 'two'})
                with patch.object(perf, 'read', return_value=target):
                    perf.re4_conditions(folder / name / 'plan-test' / 'run', base)
                self.assertEqual(base['modules'], {'NR-Nexus/runtime.dll': 'one', other: 'two'})
                self.assertEqual(base['checkpoint'], 'reviewed')

    def test_legacy_baseline_and_consistent_scene_requests(self):
        facts = dict(settings={'NeuralUplift': True})
        legacy = dict(outputs=[])
        feed = dict(outputs=[], requested={'NRSceneTAA': False, 'NRSceneMotionPolicy': 1})
        self.assertIs(perf.with_requested(facts, [dict(before=legacy, after=legacy)]), facts)
        samples = [dict(before=feed, after=feed)] * 2
        merged = perf.with_requested(facts, samples)
        self.assertEqual(merged['settings'], facts['settings'] | feed['requested'])
        self.assertEqual(merged['requested'], feed['requested'])
        self.assertEqual(perf.with_requested(merged, samples), merged)
        self.assertNotIn('NRSceneTAA', facts['settings'])

    def test_comparison_is_a_stable_process_local_condition_outside_settings(self):
        controls = dict(NRSceneFeed=True, NRUnifiedDLSSSR=True, NRDLSSSRMode=7)
        feed = dict(requested=controls, outputs=[], comparison='estimated')
        facts = dict(settings={'NeuralUplift': False})
        baseline = perf.with_requested(facts, [dict(before=feed, after=feed)])
        self.assertEqual(baseline['comparison'], 'estimated')
        self.assertEqual(baseline['settings'], facts['settings'] | controls)
        self.assertEqual(perf.with_requested(baseline, [dict(before=feed, after=feed)]), baseline)
        for change in (dict(comparison='native'), dict(comparison=None), dict(requested=None),
                       dict(requested=controls | {'NRDLSSSRMode': 6})):
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                perf.with_requested(facts, [dict(before=feed, after=feed | change)])
        for change in (dict(NRSceneFeed=1), dict(NRUnifiedDLSSSR=0), dict(NRDLSSSRMode=True),
                       dict(NRDLSSSRMode=8), dict(NRDLSSSRMode=-1)):
            invalid = feed | dict(requested=controls | change)
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                perf.with_requested(facts, [dict(before=invalid, after=invalid)])

    def test_unified_sr_comparison_rejects_an_unrelated_motion_source_or_missing_evidence(self):
        controls = dict(NRSceneFeed=True, NRUnifiedDLSSSR=False, NRDLSSSRMode=0)
        base = dict(gpu=1, addon='dll', client=[16, 9], build='fixture', comparison='auto', settings=controls)
        first = dict(baseline=base, script_sha256='x', providers_sha256='p', monitor_sha256='m', plan={})
        second = first | dict(baseline=base | dict(settings=controls | dict(NRUnifiedDLSSSR=True)))
        self.assertTrue(perf.compare(first, second, ['NRUnifiedDLSSSR'])['matched_recorded_conditions'])
        second['baseline']['comparison'] = 'estimated'
        result = perf.compare(first, second, ['NRUnifiedDLSSSR'])
        self.assertEqual(result['other_conditions']['comparison'], ['auto', 'estimated'])
        self.assertFalse(result['matched_recorded_conditions'])
        del second['baseline']['comparison']
        self.assertIn('scene_feed_controls', perf.compare(first, second, ['NRUnifiedDLSSSR'])['unknown'])
        self.assertEqual(perf.preset_evidence(dict(ok=True, settings=controls))['settings'], controls)

    def test_preset_reports_do_not_infer_execution_from_creation_or_raw_driver_fields(self):
        reply = dict(ok=True, settings=dict(NRDLSSSRPreset=11, NRDLSSSRQuality=4, unexpected='private'),
                     sr=dict(active=True, source='Scene Feed', api='DX11', requested=dict(enabled=True, preset=11),
                             create_preset=11, create_quality=5, game_mode=5, ngx_preset=-1, token=123),
                     driver=dict(available=True, failed=False, ambiguous=False, evaluated=False,
                                 preset_overridden=False, reported_preset=13, preset=-1, unexpected='private'))
        evidence = perf.preset_evidence(reply)
        self.assertEqual(evidence['source'], 'unknown')
        self.assertIsNone(evidence['reported_preset'])
        self.assertNotIn('private', str(evidence))
        self.assertEqual(evidence['sr']['token'], 123)
        self.assertEqual(evidence['sr']['requested'], dict(enabled=True, preset=11))
        reply['driver'].update(preset=13, preset_overridden=True)
        evidence = perf.preset_evidence(reply)
        self.assertEqual((evidence['source'], evidence['preset_name'], evidence['driver_override']), ('driver', 'M', True))
        self.assertEqual(evidence['sr']['create_preset'], 11)
        reply['sr'].update(ngx_preset=13, ngx_preset_override=True)
        self.assertEqual(perf.preset_evidence(reply)['source'], 'ngx_and_driver')
        reply['sr'].update(ngx_preset=11, ngx_preset_override=False)
        conflict = perf.preset_evidence(reply)
        self.assertEqual(conflict['source'], 'conflict')
        self.assertIsNone(conflict['reported_preset'])
        self.assertEqual((conflict['sr']['ngx_preset'], conflict['driver']['preset']), (11, 13))
        for invalid in (dict(ambiguous=True), dict(failed=True), dict(available=False), dict(preset=255)):
            test = reply | dict(driver=reply['driver'] | invalid)
            self.assertEqual(perf.preset_evidence(test)['source'], 'ngx')
        reply['sr'].update(active=False)
        reply['driver'].update(ambiguous=True)
        self.assertEqual(perf.preset_evidence(reply)['source'], 'unknown')

    def test_preset_window_requires_the_same_active_scene_feature_and_two_ngx_reports(self):
        sr = dict(active=True, pending=False, token=8, source='Scene Feed', api='DX11', ngx_preset=13)
        edge = perf.preset_evidence(dict(ok=True, sr=sr))
        self.assertEqual(perf.preset_window(dict(before_dlss=edge, after_dlss=edge))['scene_ngx_preset'], 13)
        for edit in (dict(token=9), dict(active=False), dict(pending=True), dict(source='FSR'), dict(api='DX12'),
                     dict(ngx_preset=16), dict(ngx_preset=11)):
            changed = perf.preset_evidence(dict(ok=True, sr=sr | edit))
            result = perf.preset_window(dict(before_dlss=edge, after_dlss=changed))
            self.assertIsNone(result['scene_ngx_preset'])
            self.assertEqual(result['conflict'], edit == dict(ngx_preset=11))

    def test_preset_unknown_legacy_and_unavailable(self):
        self.assertEqual(self.period([packet(15)])['dlss']['before']['source'], 'unknown')
        self.assertFalse(perf.preset_evidence(dict(ok=False, reason='runtime_busy'))['available'])
        evidence = perf.preset_evidence(dict(ok=True, sr=dict(active=True, source='private', api='private'),
            driver=dict(available=True, failed=False, ambiguous=False, evaluated=True, preset_overridden=False,
                        quality_overridden=True, preset=11)))
        self.assertEqual((evidence['source'], evidence['preset_name'], evidence['driver_override']), ('driver', 'K', False))
        self.assertNotIn('private', str(evidence))

    def test_inconsistent_scene_requests_never_produce_a_single_measurement_baseline(self):
        feed = dict(outputs=[], requested={'NRSceneTAA': False})
        for other in (dict(outputs=[]), dict(requested={'NRSceneTAA': 0}), dict(requested={'NRSceneTAA': True})):
            with self.subTest(other=other), self.assertRaisesRegex(RuntimeError, 'changed or unavailable'):
                perf.with_requested(dict(settings={}), [dict(before=feed, after=other)])
        with self.assertRaisesRegex(RuntimeError, 'Conflicting NRSceneTAA'):
            perf.with_requested(dict(settings={'NRSceneTAA': True}), [dict(before=feed, after=feed)])

    def test_comparison_reports_extra_factors_and_missing_gpu(self):
        first = dict(baseline=dict(game='stray', client=[1, 2], gpu={'device': 7}, addon='hash', build='v',
                                   settings={'NRSceneTAA': False}), script_sha256='x', providers_sha256='p',
                     monitor_sha256='m', plan={'samples': ['static']})
        second = first | dict(baseline=first['baseline'] | dict(settings={'NRSceneTAA': True}))
        self.assertTrue(perf.compare(first, second, ['NRSceneTAA'])['matched_recorded_conditions'])
        second['baseline']['gpu'] = None
        second['baseline']['settings']['unexpected'] = True
        result = perf.compare(first, second, ['NRSceneTAA'])
        self.assertFalse(result['matched_recorded_conditions'])
        self.assertIn('gpu', result['unknown'])
        self.assertIn('unexpected', result['changed_settings'])

    def test_trace_capacity_scales_with_the_whole_plan(self):
        pair = ['static', 'turn']
        self.assertEqual(perf.trace_limit_mib(pair), 512)
        self.assertEqual(perf.trace_limit_mib(pair * 4), 512)
        self.assertEqual(perf.trace_limit_mib(pair * 12), 1536)

    def test_closed_etl_is_registered_for_review_and_screenshots_stay_outside_windows(self):
        ticks = iter(range(10, 99999))
        with project_temporary_directory() as folder:
            root = Path(folder)
            review = root / 'capture-review'
            review.mkdir()
            state = dict(settings={}, identity={'resolution_hash': 3})
            meta = dict(plan=dict(mode='read', options={'measure': True}, samples=['static', 'turn']),
                        qpc_frequency=1000, initial_state=state, samples=[])
            client = Mock(timeout=3)
            busy = dict(ok=True, scene_feed=dict(outputs=[{'id': 'busy'}], nr_stages=None))
            ready = dict(ok=True, scene_feed=dict(outputs=[{'id': 'ready'}], nr_stages={'Present': {}}))
            old = dict(ok=True, scene_feed=dict(outputs=[]))
            client.scene_feed.side_effect = [busy, ready, busy, busy, busy, old, ready]
            client.status.return_value = dict(ok=True, state=state)
            marker = dict(ok=True, sr=dict(active=True, ngx_preset=13, ngx_preset_override=True))
            hdr = dict(ok=True, reason='hdr_status', hdr=dict(state='active', output=1, accepted=5))
            missing = dict(ok=False, reason='unavailable')
            client.sr_output_marker.side_effect = [dict(ok=False, reason='runtime_busy'),
                                                   marker, hdr, marker, hdr, marker, missing, marker, hdr]

            @contextmanager
            def trace(*args, **kwargs):
                self.assertEqual(args[2], perf.trace_limit_mib(meta['plan']['samples']))
                etl = root / 'vfg-display.etl'
                etl.write_bytes(b'fixture')
                record = dict(session='fixture')
                try:
                    yield record
                finally:
                    record.update(stopped=True, etl_sha256=perf.runner.sha(etl))

            def image(owner, path, *, activate):
                self.assertFalse(activate)
                path.write_bytes(b'fixture')
                return dict(width=2, height=1)

            clock = SimpleNamespace(monotonic=lambda: next(ticks), sleep=lambda _: None)
            baseline = dict(gpu=None, settings={}, resolution=3, client=[2, 1])
            metrics = [dict(created=77, cpu_seconds=n) for n in range(4)]
            with (patch.object(perf, 'time', clock), patch.object(perf, 'baseline', return_value=baseline),
                  patch.dict(perf.os.environ, NR_NEXUS_BRIDGE_TELEMETRY='1'),
                  patch.object(perf.desktop, 'process_metrics', side_effect=metrics),
                  patch.object(perf.runner.output_lifecycle, 'require_open_game_capture'),
                  patch.object(perf.vfg, 'clock', side_effect=lambda: next(ticks)),
                  patch.object(perf.vfg, 'trace', trace), patch.object(perf.desktop, 'capture', side_effect=image),
                  patch.object(perf.vfg, 'movement', return_value=[dict(dx=180)])):
                perf.measure(root, self.owner, {}, meta, client, Mock(), 100000)
            self.assertEqual([m['source'] for _, m in meta['cpu']], [0, 1, 2, 3])
            self.assertEqual(len(list(review.glob('*.png'))), 4)
            self.assertEqual((review / 'vfg-display.etl').read_bytes(), b'fixture')
            self.assertFalse((root / 'vfg-display.etl').exists())
            for item in meta['samples']:
                self.assertLess(item['before_evidence']['screenshot_end'], item['start'])
                self.assertLess(item['end'], item['after_evidence']['screenshot_begin'])
                self.assertLess(item['before_dlss']['end_qpc'], item['start'])
                self.assertLess(item['end'], item['after_dlss']['begin_qpc'])
                self.assertLess(item['before_hdr']['end_qpc'], item['start'])
                self.assertLess(item['end'], item['after_hdr']['begin_qpc'])
                self.assertEqual(item['before_dlss']['preset_name'], 'M')
            first, second = meta['samples']
            self.assertEqual(first['before'], ready['scene_feed'])
            self.assertEqual(first['before_evidence']['scene_reads'], 2)
            self.assertTrue(first['before_evidence']['nr_stages_available'])
            self.assertEqual(first['after'], busy['scene_feed'])
            self.assertEqual(first['after_evidence']['scene_reads'], 3)
            self.assertFalse(first['after_evidence']['nr_stages_available'])
            self.assertEqual(second['before_evidence']['scene_reads'], 1)
            self.assertFalse(second['before_evidence']['nr_stages_available'])
            self.assertEqual(first['before_hdr']['output'], hdr['hdr'])
            self.assertIsNone(second['before_hdr']['output'])
            self.assertEqual([call.args for call in client.sr_output_marker.call_args_list],
                             [('status',)] + [('status',), ('hdr_status',)] * 4)
            client.set.assert_not_called()


if __name__ == '__main__':
    unittest.main()
