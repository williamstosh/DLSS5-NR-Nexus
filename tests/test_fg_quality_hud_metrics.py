import csv
from pathlib import Path
import sys
import tempfile
import unittest

import numpy as np

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import fg_quality_hud as fixture
from fg_quality_hud_metrics import analyze


class HudAlphaMetrics(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='hud-alpha-',dir=fixture.ROOT/'tmp')
        self.addCleanup(self.tmp.cleanup)
        self.base=Path(self.tmp.name)
        self.source=self.base/'source'
        self.w,self.h,self.n=256,128,7
        fixture.create(self.source,self.w,self.h,self.n,'RGBA8',False)

    def predict(self,name,factor,frozen=False):
        case=self.base/name
        case.mkdir()
        source=np.memmap(self.source/'frames.raw',dtype=np.uint8,mode='r',shape=(self.n,self.h,self.w,4))
        _,alpha=fixture.hud(self.w,self.h)
        partial=(alpha>.10)&(alpha<.85)
        with (case/'predictions.raw').open('wb') as raw,(case/'predictions.csv').open('w',newline='') as manifest:
            writer=csv.writer(manifest)
            writer.writerow(('left','right','target','phase','producer_ms','full_ms'))
            for left in range(0,((self.n-1)//factor)*factor,factor):
                for j in range(1,factor):
                    frame=source[left+j].copy()
                    if frozen and j>1:
                        frame[partial]=source[left+j-1][partial]
                    raw.write(frame.tobytes())
                    writer.writerow((left,left+factor,left+j,j/factor,1,1.5))
        fixture.score(self.source,case,factor)
        return case

    def test_true_motion_and_frozen_alpha(self):
        exact=analyze(self.source,self.predict('exact',3),3)['summary']
        self.assertEqual(exact['semi_mae'],0)
        self.assertEqual(exact['semi_temporal_change_mae'],0)
        self.assertGreater(exact['semi_motion_ref_mae'],0)
        self.assertEqual(exact['semi_motion_ref_mae'],exact['semi_motion_pred_mae'])
        frozen=analyze(self.source,self.predict('frozen',3,True),3)['summary']
        self.assertGreater(frozen['semi_mae'],0)
        self.assertGreater(frozen['semi_temporal_change_mae'],0)
        self.assertLess(frozen['semi_motion_pred_mae'],frozen['semi_motion_ref_mae'])
        self.assertEqual(frozen['world_edge_mae'],0)
        self.assertEqual(frozen['opaque_mae'],0)

    def test_twofold_has_no_intermediate_pair(self):
        result=analyze(self.source,self.predict('twofold',2),2)['summary']
        self.assertEqual(result['semi_mae'],0)
        self.assertIsNone(result['semi_temporal_change_mae'])

    def test_changed_prediction_rejected(self):
        case=self.predict('tamper',3)
        with (case/'predictions.raw').open('r+b') as raw:
            byte=raw.read(1); raw.seek(0);raw.write(bytes([byte[0]^1]))
        with self.assertRaises(ValueError):
            analyze(self.source,case,3)


if __name__=='__main__':
    unittest.main()
