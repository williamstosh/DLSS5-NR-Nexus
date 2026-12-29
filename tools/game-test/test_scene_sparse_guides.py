"""Synthetic source planes and SDK events. No driver, ETW session or game required."""
from pathlib import Path
import unittest

import numpy as np

import scene_sparse_guides as guides


class SparseGuides(unittest.TestCase):
    def setUp(self):
        tmp = guides.project_temporary_directory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        region = dict(Left=1880, Top=1512, Width=64, Height=16)
        raw = np.zeros((1024, 4), '<u2')
        raw[:2, :2] = [[32767, 32767], [32768, 32767]]
        uv = np.zeros((1024, 2), '<f2')
        uv[1, 0] = -.00003
        uv[2, 1] = .25
        mask = np.zeros(1024, 'u1')
        mask[:3] = [2, 2, 1]
        result = uv.copy()
        result[3, 1] = -.25
        tagged = result.copy()
        tagged[1, 1] = .25

        def save(name, array, fmt):
            array.tofile(self.folder / name)
            return dict(file=name, x=1880, y=1512, width=64, height=16, format=fmt, row_pitch=array.nbytes // 16)

        self.source = dict(schema='scene-feed/1', api='d3d11', frame=31, stream='4', session='1',
                           shader='0x3DE48FAE', qpc=50, **{'pass': 3}, constant_buffers=[],
                           candidates=[dict(save('t3.bin', raw, 11), id=123, slot=3)],
                           decoded=dict(type='ue4', width=3840, height=2160, motion=100, coverage=101, depth=102,
                                        motion_plane=save('m.bin', uv, 34), coverage_plane=save('c.bin', mask, 62)))
        transfer = dict(Epoch=2, Fence=700, FenceValue=32, Motion12=400, Coverage12=401)
        binding = dict(Epoch=2, Context=55, PresentId=80, ColorVersion=32, GuideFence=700, GuideFenceValue=32,
                       InputMotion=600, TaggedMotion=650, InputDepth=601, TaggedDepth=651)
        nr = dict(Epoch=2, BridgeFence=800, BridgeValue=15, SrCapture=0)
        events = {
            'SceneConsumer': dict(Epoch=4, OutputGeneration=4, Motion='reconstructed', Consumer='nr'),
            'SceneSparseSrEvaluate': dict(SceneEpoch=4, Motion11=100, Depth11=102, Accepted=True, Pass=3),
            'SceneSparseTransfer': dict(transfer, Motion11=100, Coverage11=101, Depth11=102, Depth12=402),
            'SceneSparsePixels': dict(transfer, **region, NormalizedMotion=600, Completed=32, Composed=True,
                                      Pixels=(uv.tobytes() + result.tobytes() + mask.tobytes()).hex()),
            'StandaloneXeFGNrEvaluate': dict(nr, Pass=0, DX11Bridge=True, BoundMotion=600, Accepted=True),
            'StandaloneXeFGNrCopy11': dict(nr, PassMask=1, Completed=True, OutputReady=True),
            'StandaloneXeFGGuideAccepted': dict(binding, Fence=900, FenceValue=42),
            'StandaloneXeFGGuidePixels': dict(binding, **region, TagFence=900, TagFenceValue=42, Completed=43,
                                               Pixels=(result.tobytes() + tagged.tobytes() + bytes(2048)).hex())}
        self.rows = [dict(pid=17, task=key, qpc=61, fields=dict(Sequence='31', **{
            k: str(v).lower() for k, v in values.items()})) for key, values in events.items()]
        self.scope = dict(pid=17, start_qpc=40, end_qpc=95)
        self.events = guides.index_events(self.rows, self.scope)[31]

    def join(self):
        return guides.join_frame(self.folder, self.source, self.events)

    def test_independent_scene_and_guide_epochs_and_actual_tag_changes(self):
        report = self.join()
        self.assertTrue(report['sr']['Accepted'])
        self.assertEqual(report['consumers'][0]['Motion'], 'reconstructed')
        frame, = report['transfers']
        self.assertTrue(frame['nr'][0]['written'])
        self.assertEqual(frame['counts'], dict(written=2, written_zero=1, camera=1, unknown=1021, clear=1022,
            invalid_mask=0, wrong_written_mask=0, wrong_zero_decode=0, changed_mask=0, changed_import=0,
            changed_supplied=0, filled_unknown=1, camera_nonzero=1, nonfinite=0, changed_ingress=0,
            tagged_nonfinite=0, tagged_unchanged=dict(written=1, written_zero=1, camera=1, unknown=1021)))
        self.assertEqual(frame['examples']['written_zero']['tagged_uv'], [0., 0.])

    def test_not_matched_by_pid_sequence_or_resource_reuse_alone(self):
        self.rows[2]['pid'] = 18
        self.rows[1]['fields']['Sequence'] = '33'
        self.rows[0]['qpc'] = 99
        self.events = guides.index_events(self.rows, self.scope)[31]
        self.assertFalse(self.join()['transfers'])
        self.assertFalse(self.join()['consumers'])
        self.assertIsNone(self.join()['sr'])

    def test_unretired_or_duplicate_normalization_never_inferred_from_sdk(self):
        sample = self.events['SceneSparsePixels'][0]
        for value in (31, 2**64 - 1):
            sample['Completed'] = value
            self.assertIsNone(self.join()['transfers'][0]['normalized'])
        sample['Completed'] = 32
        self.events['SceneSparsePixels'].append(sample)
        self.assertIsNone(self.join()['transfers'][0]['normalized'])

    def test_scaled_ingress_joins_the_shared_guide_without_claiming_a_normalization_readback(self):
        self.events['SceneSparsePixels'].clear()
        fg = self.events['StandaloneXeFGGuideAccepted'][0]
        fg.update(MotionWidth=7680, MotionHeight=4320, DepthWidth=7680, DepthHeight=4320)
        tagged = self.events['StandaloneXeFGGuidePixels'][0]
        tagged.update(Left=3760, Top=3024)
        uv = np.fromfile(self.folder / 'm.bin', '<f2').reshape(16, 64, 2)
        ingress = uv[:8, :32].repeat(2, axis=0).repeat(2, axis=1)
        ingress[0, 0, 1] = .125  # Corrupt one of four explicit zeroes.
        ingress[0, 7, 1] = -.25  # A filled hole, not a changed supplied vector.
        tagged['Pixels'] = (ingress.tobytes() * 2 + bytes(2048)).hex()
        frame, = self.join()['transfers']
        self.assertIsNone(frame['normalized'])
        self.assertTrue(frame['nr'][0]['written'])
        self.assertTrue(frame['tag_sample'])
        mapped = frame['scaled_ingress']
        self.assertEqual(mapped['source_box'], (1880, 1512, 32, 8))
        self.assertEqual(mapped['unique_source_pixels'], 256)
        self.assertEqual(mapped['counts']['written_zero'], 4)
        self.assertEqual(mapped['counts']['camera_nonzero'], 4)
        self.assertEqual(mapped['counts']['changed_supplied_at_ingress'], 1)
        self.assertNotIn('changed_import', mapped['counts'])
        for name, key in [('StandaloneXeFGGuidePixels', 'Completed'), ('StandaloneXeFGGuideAccepted', 'GuideFenceValue'),
                          ('StandaloneXeFGGuidePixels', 'InputMotion'), ('StandaloneXeFGGuidePixels', 'Left')]:
            event = self.events[name][0]
            prior = event[key]
            event[key] = 0
            self.assertNotIn('scaled_ingress', self.join()['transfers'][0])
            event[key] = prior

    def test_partial_evidence_preserves_other_readers(self):
        self.events['SceneSparseSrEvaluate'][0]['Motion11'] = 255
        self.events['StandaloneXeFGNrCopy11'][0]['BridgeValue'] += 1
        self.events['StandaloneXeFGGuidePixels'][0]['TaggedMotion'] += 1
        report = self.join()
        frame, = report['transfers']
        self.assertIsNone(report['sr'])
        self.assertTrue(report['sr_fields']['depth']['Accepted'])
        self.assertIsNone(report['sr_fields']['motion'])
        self.assertFalse(frame['nr'][0]['written'])
        self.assertTrue(frame['nr'][0]['evaluate']['Accepted'])
        self.assertTrue(frame['fg'])
        self.assertIsNone(frame['tag_sample'])
        self.assertEqual(frame['tagged_depth'], dict(finite=1024, nonfinite=0, min=0., max=0.))
        self.assertIsNone(frame['tag_fields']['motion'])
        self.assertNotIn('changed_ingress', frame['counts'])

    def test_explicit_raster_and_independent_finite_depth(self):
        self.source['decoded'].update(width=2560, height=1600)
        sample = self.events['SceneSparsePixels'][0]
        self.assertEqual(self.join()['transfers'][0]['missing'], 'same_raster')
        sample.update(RasterWidth=2560, RasterHeight=1600)
        tagged = self.events['StandaloneXeFGGuidePixels'][0]
        depth = np.full(1024, .125, '<f2')
        depth[:3] = [np.inf, np.nan, .75]
        tagged['Pixels'] = tagged['Pixels'][:-4096] + depth.tobytes().hex()
        frame, = self.join()['transfers']
        self.assertEqual(frame['tagged_depth'], dict(finite=1022, nonfinite=2, min=.125, max=.75))
        self.assertTrue(frame['tag_sample'])
        tagged['TaggedDepth'] += 1
        frame, = self.join()['transfers']
        self.assertIsNone(frame['tag_sample'])
        self.assertNotIn('tagged_depth', frame)
        self.assertTrue(frame['tag_fields']['motion'])
        self.assertEqual(frame['counts']['changed_ingress'], 0)

    def test_raw_crop_counts_exclude_unobserved_pixels_from_gpu_evidence(self):
        raw = self.source['candidates'][0]
        path = self.folder / raw['file']
        extended = np.zeros((16, 65, 4), '<u2')
        extended[:, :64] = np.fromfile(path, '<u2').reshape(16, 64, 4)
        extended[:, 64, :2] = 32767
        extended.tofile(path)
        raw.update(width=65, row_pitch=520)
        report = self.join()
        crop = report['source_crop']
        self.assertEqual((crop['pixels'], crop['decoded_pixels']), (1040, 1024))
        self.assertEqual(crop['counts']['written_zero'], 17)
        self.assertEqual(report['transfers'][0]['counts']['written_zero'], 1)
        self.events['SceneSparseTransfer'][0]['Motion11'] += 1
        self.assertFalse(self.join()['transfers'])
        self.assertEqual(self.join()['depth_transfers'][0]['Depth12'], 402)

    def test_patch_outside_capture_preserves_sdk_receipts(self):
        self.events['SceneSparsePixels'][0]['Left'] -= 1
        frame, = self.join()['transfers']
        self.assertEqual(frame['missing'], 'patch_outside_crop')
        self.assertNotIn('counts', frame)
        self.assertTrue(frame['fg'])
        self.assertTrue(frame['nr'][0]['written'])

    def test_hash_and_region_mismatch(self):
        guides.runner.dump(self.folder / '31-3.json', self.source)
        options = dict(shader=0, frames=1, sparse_guides=True)
        before = guides.verify_dx11(self.folder, options)
        (self.folder / 'c.bin').write_bytes(bytes(1024))
        self.assertNotEqual(before, guides.verify_dx11(self.folder, options))
        self.assertEqual(self.join()['transfers'][0]['counts']['changed_mask'], 3)
        self.source['decoded']['motion_plane']['x'] = 1881
        with self.assertRaisesRegex(ValueError, 'crop'):
            self.join()


if __name__ == '__main__':
    unittest.main()
