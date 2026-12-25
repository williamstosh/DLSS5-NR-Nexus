import csv
from pathlib import Path
import sys
import tempfile
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tools'))
import fg_quality_hud_state as fixture


class HudDiscreteState(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='hud-state-', dir=fixture.ROOT/'tmp')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.source = self.root/'source'
        fixture.create(self.source, 'flat-state-dark')

    def predict(self, name, old_state=False, phase=.5):
        case = self.root/name
        case.mkdir()
        source = np.memmap(self.source/'frames.raw', dtype='u1', mode='r', shape=(fixture.N, fixture.H, fixture.W, 4))
        with (case/'predictions.raw').open('wb') as raw, (case/'predictions.csv').open('w', newline='') as manifest:
            c = csv.writer(manifest)
            c.writerow(('left','right','target','phase'))
            for left in range(0, fixture.N-1, 2):
                c.writerow((left, left+2, left+1, phase if left == 4 else .5))
                raw.write(source[left if old_state else left+1].tobytes())
        return case

    def test_exact_event_and_delayed_state(self):
        exact = fixture.score(self.source, self.predict('exact'), 2)['rows']
        event = [r for r in exact if r['event_pair']]
        self.assertEqual(len(event), 1)
        self.assertEqual(event[0]['changed_mae'], 0)
        self.assertEqual(event[0]['nearest_source_state_mae'], 0)
        self.assertGreater(event[0]['source_state_a_mae'], 0)
        delayed = fixture.score(self.source, self.predict('delayed', old_state=True), 2)['rows']
        event = [r for r in delayed if r['event_pair']][0]
        self.assertEqual(event['source_state_a_mae'], 0)
        self.assertGreater(event['changed_mae'], 0)
        self.assertEqual(event['outside_mae'], 0)

    def test_incorrect_phase_rejected(self):
        with self.assertRaises(ValueError):
            fixture.score(self.source, self.predict('incorrect-phase', phase=.25), 2)


if __name__ == '__main__':
    unittest.main()
