"""Synthetic control, ROI, host and display receipts. No desktop or GPU."""
import json
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import phase_capture as capture
import phase_report
import reflex_timing
from static_capture import read, sha
from test_reflex_timing import trace

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class PhaseProbeTests(unittest.TestCase):
    def setUp(self):
        temp = project_temporary_directory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name)
        (self.out / 'capture-review').mkdir()
        self.owner = dict(pid=123, hwnd=456, created=789, path='game.exe')
        self.step = dict(name='moving', phase_frames=2, continuous=True)
        self.settings = {'NRIndependentFG': 1}
        self.save('target.json', dict(game='stray', phase_capture=dict(
            sha256=sha(Path(capture.__file__)), steps=[self.step])))
        self.client = Mock(timeout=2)
        self.client.status.return_value = dict(state=dict(available=True, settings=self.settings))
        self.client._request.side_effect = self.command
        self.desktop = Mock()
        self.desktop.client_screen_rect.return_value = (0, 0, 3840, 2160)
        self.bad = False
        self.mask = 3

    def save(self, name, data):
        (self.out / name).write_text(json.dumps(data), encoding='utf-8')

    def command(self, req, deadline):
        self.assertEqual(req['op'], 'dlss_mfg_phase_probe')
        data = dict(capture_id=req['capture_id'], pending=True, phase='ready')
        if req['action'] == 'arm':
            data.update(phase='recording')
        elif req['action'] == 'cancel':
            data.update(phase='cancelled', pending=False)
        elif req['action'] == 'status':
            data.update(groups=2, planes=5, x=10, y=10, width=192, height=96, format=28,
                        plane_bytes=73728, chunk_bytes=capture.CHUNK,
                        records=[dict(epoch=2, sequence=50, first=0, count=1, mask=1),
                                 dict(epoch=2, sequence=51, first=2, count=2, mask=self.mask)])
        else:
            self.assertEqual(req['action'], 'read')
            # Right B first, then phases. The second group's I1 and I2
            # repeat the previous and current B respectively, ignoring alpha.
            plane = req['plane']
            pixel = ('01010100', '02020200', '03030300', '010101ff', '030303ff')[plane]
            data.update(plane=plane, offset=req['offset'], hex='' if self.bad else pixel * (capture.CHUNK // 4))
        return dict(ok=True, status='observed', capture=data)

    def collect(self):
        runner = SimpleNamespace(sha=sha, dump=lambda path, meta: self.save(path.name, meta),
                                 output_lifecycle=SimpleNamespace(CAPTURE_REVIEW='capture-review'))
        vfg = SimpleNamespace(Client=Mock(return_value=self.client), clock=iter(range(1, 300)).__next__)
        modules = dict(desktop=self.desktop, camera_sweep=Mock(), runner=runner, vfg_capture=vfg)
        with (patch.dict(sys.modules, modules),
              patch.object(capture, 'CAPTURE_DRIVE', self.out.drive.upper()),
              patch.object(capture, 'context', return_value=(self.out, self.owner, {}, 60)),
              patch.object(capture, 'time', SimpleNamespace(monotonic=iter(i / 100 for i in range(10000)).__next__, sleep=Mock()))):
            return capture.capture_phases(self.out, __file__, self.step, self.settings)

    def test_capture_then_join_variable_counts(self):
        p = self.collect()
        self.assertEqual([c.args[1] for c in self.desktop.move_camera.call_args_list], [4]*36 + [-4]*36)
        self.assertNotIn('hex', (self.out / 'moving_phases.json').read_text())
        self.save('periods.json', [p])
        self.save('guard-complete.json', dict(verified=True, collectors_stopped=True, owned_process_exited=True))
        self.save('owned-process.json', self.owner)
        self.save('capture-complete.json', dict(completed=True, pid=123))
        self.save('vfg-capture-receipt.json', dict(self.owner, start_qpc=0, end_qpc=250, stopped=True,
                                                  qpc_frequency=1000, etl_sha256='proof'))
        frames, events, pcl = [], [], []
        for i, n in enumerate((1, 2)):
            f, h, markers = trace(n + 1, 41 + i, 75 + i * 50)
            h[0]['properties'].update(Confirmed=1, Reported=n+1, Stage='present', Result=0,
                                      RecordedMask=(1 << n)-1, RequestedPhases=n, Evaluations=n,
                                      Rejected=0, Incomplete=0, Disabled=0, Reset=0, NativeDLSSG=1)
            frames.extend(f)
            events.extend(h)
            pcl.extend(markers)
        timing = reflex_timing.analyze(frames, events, pcl, [p], 1000)

        def report(preview=None):
            result = phase_report.analyze(self.out, events, timing, etl_sha256='proof',
                                          periods_sha256=sha(self.out / 'periods.json'), preview=preview)
            return result['periods'][p['name']]

        preview = Mock()
        result = report(preview)
        self.assertEqual(preview.call_args.args[0], p['name'])
        self.assertEqual(preview.call_args.args[1].size, (4 * 194, 2 * 118))
        self.assertEqual(result['comparable_pairs'], 1)
        group = result['groups'][1]
        self.assertEqual(group['repeats_previous'], [1])
        self.assertEqual(group['repeats_current'], [2])
        self.assertEqual(group['plane_order'], [0, 3, 4, 2])
        owner = dict(Output='15', OutputDevice='21', OutputView='0', OutputGeneration='2')
        turn = dict(Sequence=str(group['sequence']), Epoch='2', Motion='reconstructed', Depth='discovered')
        scene_trace = dict(valid=True, pid=123, qpc_frequency=1000, scene_events=[
            dict(task='AmdFlowDx11NrUse', qpc=100,
                 fields=dict(owner, SourceEpoch=str(group['epoch']), SourceSequence=turn['Sequence'])),
            dict(task='SceneConsumer', qpc=101, fields=dict(owner, **turn, Consumer='nr')),
            dict(task='SceneConsumer', qpc=102, fields=dict(owner, **turn, Consumer='fg')),
            dict(task='SceneConsumer', qpc=103, fields=dict(owner, **turn, Consumer='sr', OutputView='1'))])
        phase_report.attach_guides(dict(pid=123, periods={'test': result}, etl_sha256='proof'), scene_trace,
                                   dict(pid=123, start_qpc=0, end_qpc=250, qpc_frequency=1000, etl_sha256='proof'))
        self.assertEqual([r['Consumer'] for r in group['scene_consumers']], ['nr', 'fg'])
        self.assertEqual(result['comparable_pairs'], 1)
        events.append(dict(events[0], qpc=251))
        timing['groups'].append(dict(timing['groups'][0], screens=[245, 251]))
        self.assertEqual(report()['comparable_pairs'], 1)
        timing['groups'].pop()
        events.pop()
        events.append(events[0])
        self.assertEqual(report()['comparable_pairs'], 0)
        events.pop()
        events[0]['pid'] += 1
        with self.assertRaisesRegex(ValueError, 'outside capture'):
            report()
        events[0]['pid'] -= 1
        (self.out / 'capture-review/moving_phases/planes.raw').write_bytes(b'bad')
        with self.assertRaisesRegex(ValueError, 'incomplete'):
            report()

    def test_cancel_on_invalid_chunk(self):
        self.bad = True
        with self.assertRaisesRegex(ValueError, 'chunk'):
            self.collect()
        self.assertEqual(self.client._request.call_args.args[0]['action'], 'cancel')
        self.assertFalse(read(self.out / 'moving_phases.json')['complete'])

    def test_incomplete_mask_does_not_read_any_plane(self):
        self.mask = 1
        with self.assertRaisesRegex(ValueError, 'phase order'):
            self.collect()
        self.assertEqual([c.args[0]['action'] for c in self.client._request.call_args_list],
                         ['arm', 'status', 'cancel'])

    def test_no_input_without_foreground_or_sealed_step(self):
        self.step['phase_frames'] = 3
        with self.assertRaisesRegex(ValueError, 'step'):
            self.collect()
        self.step['phase_frames'] = 2
        self.desktop.require_foreground.side_effect = RuntimeError('focus lost')
        with self.assertRaisesRegex(RuntimeError, 'focus lost'):
            self.collect()
        self.desktop.move_camera.assert_not_called()
        self.client._request.assert_not_called()


if __name__ == '__main__':
    unittest.main()
