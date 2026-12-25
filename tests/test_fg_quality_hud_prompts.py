import csv
import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'tools'))
import fg_quality_hud_events as events
import fg_quality_hud_native as native


class HudPromptMetrics(unittest.TestCase):
    def test_event_geometry(self):
        _, _, start = events.layer(0)
        _, _, middle = events.layer(7)
        _, _, end = events.layer(14)
        self.assertTrue(np.array_equal(start[0][1], middle[0][1]))
        self.assertFalse(np.array_equal(start[1][1], middle[1][1]))
        self.assertEqual([s[0] for s in start].count('event'), 0)
        self.assertEqual([s[0] for s in middle].count('event'), 1)
        self.assertEqual([s[0] for s in end].count('event'), 1)
        self.assertFalse(np.array_equal(middle[-1][1], end[-1][1]))

    def test_native_moving_prompt_and_manifest(self):
        with tempfile.TemporaryDirectory(prefix='native-prompt-', dir=ROOT/'tmp') as td:
            source, case = Path(td)/'reference', Path(td)/'prediction'
            source.mkdir(); case.mkdir()
            w,h,n = 512,256,7
            rgb = np.full((n,h,w), np.uint32(50 | 50<<10 | 50<<20 | 3<<30), dtype='<u4')
            rois = []
            white = np.uint32(900 | 900<<10 | 900<<20 | 3<<30)
            for t in range(n):
                x = 180 + 4*t
                rois.append([x, 80, 10, 10])
                rgb[t,80:90,x:x+10] = white
            raw = source/'frames.raw'
            raw.write_bytes(rgb.tobytes())
            manifest = dict(width=w,height=h,num_frames=n,layout='pq',roi=rois,
                            converted_sha256=hashlib.sha256(raw.read_bytes()).hexdigest())
            (source/'source.json').write_text(json.dumps(manifest))
            with (source/'timestamps.csv').open('w',newline='') as f:
                writer = csv.writer(f); writer.writerow(('index','qpc'))
                writer.writerows((t,1000*t) for t in range(n))
            with (case/'predictions.raw').open('wb') as p, (case/'predictions.csv').open('w',newline='') as f:
                writer = csv.writer(f)
                writer.writerow(('left','right','target','phase','producer_ms','full_ms'))
                for left in (0,3):
                    for j in (1,2):
                        target = left+j
                        frame = rgb[target].copy()
                        frame[92,rois[target][0]] = white
                        p.write(frame.tobytes())
                        writer.writerow((left,left+3,target,j/3,1.,1.5))
            native.score(source,case,3)
            answer=json.loads((case/'native-prompt-score.json').read_text())['summary']
            self.assertEqual(answer['groups'],2)
            self.assertEqual(answer['ink_mae'],0.)
            self.assertEqual(answer['world_mae'],0.)
            self.assertEqual(answer['false_white_px'],1.)
            self.assertGreater(answer['excess_white'],0.)
            manifest['roi'][0] = [w,80,10,10]
            (source/'source.json').write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError,'ROI outside'):
                native.score(source,case,3)
            manifest['roi'][0] = [180,80,10,10]
            (source/'source.json').write_text(json.dumps(manifest))
            rows=(case/'predictions.csv').read_text().splitlines()
            (case/'predictions.csv').write_text('\n'.join(rows[:3]))
            with self.assertRaisesRegex(ValueError,'complete'):
                native.score(source,case,3)


if __name__ == '__main__':
    unittest.main()
